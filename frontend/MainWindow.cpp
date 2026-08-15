#include "MainWindow.h"
#include "BusDebugger.h"
#include "DisplayWidget.h"
#include <QCloseEvent>
#include <QKeyEvent>
#include <QStatusBar>
#include <QMenuBar>
#include <QMenu>
#include <QAction>
#include <QSettings>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QFileDialog>
#include <QInputDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QRadioButton>
#include <QCheckBox>
#include <QLineEdit>
#include <QLabel>
#include <QSpinBox>
#include <QButtonGroup>
#include <QIntValidator>
#include <QScrollArea>
#include <QFrame>
#include <cstddef>
#include <vector>
#include "../core/Tracer.h"

// ===========================================================================
// Control mapping
// ===========================================================================
//
// s_controlMap[button] holds every Qt::Key code that activates `button`
// (see LeapsterButton in Bus.h). More than one key may map to the same
// button. This is the variable a future "Control Mapping..." settings
// dialog would read and rewrite — same pattern as Tracer::s_regsToDump /
// Tracer::getRegsToDump(), which Options -> Trace RegDump Settings...
// already edits the same way.
//
// Hardcoded to defaults by seedDefaultControlMap() the first time the app
// runs with nothing saved; after that, saveSettings()/loadSettings() round
// -trip it through the registry (QSettings, "Controls" group), same
// mechanism as window geometry.
//
// NOTE: Qt's key() does not distinguish left vs. right Ctrl/Shift/Alt —
// Qt::Key_Control and Qt::Key_Shift fire identically regardless of which
// side is pressed. So although the defaults below are documented as
// "Left Ctrl" / "Left Shift" (matching other emulators' conventions),
// either Ctrl or either Shift key will currently trigger Home/Hint.
// Distinguishing sides would need native scan-code checks (e.g.
// nativeVirtualKey() against VK_LCONTROL/VK_RCONTROL on Windows) — worth
// adding later if it matters, but out of scope for now.
// ---------------------------------------------------------------------------
static std::vector<std::vector<int> > s_controlMap;

static void seedDefaultControlMap()
{
    s_controlMap.assign(static_cast<size_t>(ButtonCount), std::vector<int>());

    s_controlMap[ButtonUp].push_back(Qt::Key_W);
    s_controlMap[ButtonUp].push_back(Qt::Key_Up);

    s_controlMap[ButtonDown].push_back(Qt::Key_S);
    s_controlMap[ButtonDown].push_back(Qt::Key_Down);

    s_controlMap[ButtonLeft].push_back(Qt::Key_A);
    s_controlMap[ButtonLeft].push_back(Qt::Key_Left);

    s_controlMap[ButtonRight].push_back(Qt::Key_D);
    s_controlMap[ButtonRight].push_back(Qt::Key_Right);

    s_controlMap[ButtonB].push_back(Qt::Key_Z);
    s_controlMap[ButtonB].push_back(Qt::Key_K);

    s_controlMap[ButtonA].push_back(Qt::Key_X);
    s_controlMap[ButtonA].push_back(Qt::Key_L);

    s_controlMap[ButtonHome].push_back(Qt::Key_1);
    s_controlMap[ButtonHome].push_back(Qt::Key_Control); // "Left Ctrl" — see note above

    s_controlMap[ButtonHint].push_back(Qt::Key_2);
    s_controlMap[ButtonHint].push_back(Qt::Key_Shift);   // "Left Shift" — see note above

    s_controlMap[ButtonPause].push_back(Qt::Key_3);
    s_controlMap[ButtonPause].push_back(Qt::Key_Pause);

    s_controlMap[ButtonVolumeDown].push_back(Qt::Key_Minus);
    s_controlMap[ButtonVolumeUp].push_back(Qt::Key_Equal);

    // ButtonBrightnessDown / ButtonBrightnessUp / ButtonContrast intentionally
    // left with no keys mapped for now.
}

std::vector<std::vector<int> > &MainWindow::controlMap()
{
    return s_controlMap;
}

// ===========================================================================
// Construction / destruction
// ===========================================================================

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , m_emuThread(new QThread(this))
    , m_emuCore(new EmulatorCore())
    , m_busDebugger(0)
    , m_dockDebugger(0)
    , m_dockConsole(0)
    , m_dockRegisters(0)
    , m_debuggerWidget(0)
    , m_consoleWidget(0)
    , m_registerWidget(0)
    , m_emuPanel(0)
    , m_traceAction(0)
    , m_runForAction(0)
    , m_watchpointAction(0)
    , m_dumpBusAction(0)
    , m_controlPollTimer(new QTimer(this))
{
    m_busDebugger = new BusDebugger(m_emuCore, this);

    setupUi();
    setupDocks();
    loadSettings();
    startEmulatorThread();

    // Poll m_heldKeys against controlMap() at ~60 Hz (same cadence as the
    // ADC/touch tick on the emulation thread) and push the resulting
    // GIODataIn bitmask to the core. A plain direct call to
    // setButtonState() is safe cross-thread here for the same reason
    // DisplayWidget's touchStateChanged->setTouchState connection is safe:
    // the slot only writes a QAtomicInt, nothing Qt-affine.
    m_controlPollTimer->setInterval(16); // ~62.5 Hz
    connect(m_controlPollTimer, SIGNAL(timeout()), this, SLOT(onControlPollTick()));
    m_controlPollTimer->start();
}

MainWindow::~MainWindow()
{
    // closeEvent() normally runs stopEmulatorThread() first.  This call is a
    // safety net for programmatic destruction (e.g. tests).
    stopEmulatorThread();
}

// ===========================================================================
// setupUi
// ===========================================================================

void MainWindow::setupUi()
{
    setWindowTitle("LeapPCX");
    setMinimumSize(320, 240);
    resize(720, 700);

    setDockNestingEnabled(true);

    setCorner(Qt::TopLeftCorner,     Qt::LeftDockWidgetArea);
    setCorner(Qt::BottomLeftCorner,  Qt::LeftDockWidgetArea);
    setCorner(Qt::TopRightCorner,    Qt::RightDockWidgetArea);
    setCorner(Qt::BottomRightCorner, Qt::BottomDockWidgetArea);

    // --- Menu bar ---
    QMenu *fileMenu = menuBar()->addMenu(tr("&File"));

    QAction *loadBiosRomAction = new QAction(tr("Load &BIOS ROM..."), this);
    connect(loadBiosRomAction, SIGNAL(triggered()), this, SLOT(onLoadBiosRom()));

    QAction *loadCartRomAction = new QAction(tr("Load &Cartridge ROM..."), this);
    connect(loadCartRomAction, SIGNAL(triggered()), this, SLOT(onLoadCartRom()));

    fileMenu->addAction(loadBiosRomAction);
    fileMenu->addAction(loadCartRomAction);
    fileMenu->addSeparator();

    QAction *exitAct = fileMenu->addAction(tr("E&xit"));
    exitAct->setShortcut(QKeySequence(Qt::ALT + Qt::Key_F4));
    connect(exitAct, SIGNAL(triggered()), this, SLOT(close()));

    menuBar()->addMenu(tr("&View")); // populated in setupDocks()

    // --- Debug menu ---
    QMenu *debugMenu = menuBar()->addMenu(tr("&Debug"));

    m_traceAction = new QAction(tr("Start &Trace..."), this);
    m_traceAction->setCheckable(true);
    m_traceAction->setShortcut(QKeySequence(tr("Ctrl+T")));
    m_traceAction->setToolTip(tr("Record an instruction trace file in MAME format"));
    connect(m_traceAction, SIGNAL(triggered()), this, SLOT(onTraceToggle()));
    debugMenu->addAction(m_traceAction);

    m_runForAction = new QAction(tr("Run &For / Until..."), this);
    m_runForAction->setShortcut(QKeySequence(tr("Ctrl+F")));
    m_runForAction->setToolTip(tr("Run the emulator until an instruction count or PC/mnemonic condition is reached"));
    connect(m_runForAction, SIGNAL(triggered()), this, SLOT(onRunFor()));
    debugMenu->addAction(m_runForAction);

    m_watchpointAction = new QAction(tr("&Add Watchpoint..."), this);
    m_watchpointAction->setToolTip(tr("Set a watchpoint on a bus address to log reads and/or writes in the console"));
    connect(m_watchpointAction, SIGNAL(triggered()), this, SLOT(onWatchpointAction()));
    debugMenu->addAction(m_watchpointAction);

    QAction *irqHandlingSettingsAction = new QAction(tr("&IRQ Handling Settings..."), this);
    irqHandlingSettingsAction->setToolTip(tr("Notify in console and/or pause emulation when a specific (or any) IRQ fires"));
    connect(irqHandlingSettingsAction, SIGNAL(triggered()), this, SLOT(onIrqHandlingSettings()));
    debugMenu->addAction(irqHandlingSettingsAction);

    //debugMenu->addSeparator();

    m_dumpBusAction = new QAction(tr("&Dump System Bus Portion..."), this);
    m_dumpBusAction->setToolTip(tr("Save a range of the system bus address space to a raw binary file"));
    connect(m_dumpBusAction, SIGNAL(triggered()), this, SLOT(onDumpBusPortion()));
    debugMenu->addAction(m_dumpBusAction);

    // --- Options menu ---
    QMenu *optionsMenu = menuBar()->addMenu(tr("&Options"));

    QAction *regDumpSettingsAction = new QAction(tr("Trace &RegDump Settings..."), this);
    connect(regDumpSettingsAction, SIGNAL(triggered()), this, SLOT(onTraceRegDumpSettings()));
    optionsMenu->addAction(regDumpSettingsAction);

    // --- Central panel (display canvas + control bar) ---
    m_emuPanel = new EmulatorPanel(this);
    setCentralWidget(m_emuPanel);

    // --- Status bar ---
    statusBar()->showMessage(tr("Idle \xe2\x80\x94 load a BIOS ROM to begin."));
}

// ===========================================================================
// setupDocks
// ===========================================================================

void MainWindow::setupDocks()
{
    // --- Debugger dock (left, top half) ---
    m_dockDebugger = new QDockWidget(tr("Debugger"), this);
    m_dockDebugger->setObjectName("DockDebugger");
    m_dockDebugger->setAllowedAreas(Qt::AllDockWidgetAreas);

    m_debuggerWidget = new DebuggerWidget(m_busDebugger, m_dockDebugger);
    m_dockDebugger->setWidget(m_debuggerWidget);

    HexViewerWidget *hexViewer = m_debuggerWidget->hexViewer();
    connect(m_emuCore, SIGNAL(paused()),  hexViewer, SLOT(onEmulatorPaused()));
    connect(m_emuCore, SIGNAL(resumed()), hexViewer, SLOT(onEmulatorResumed()));

    // --- Console dock (left, below debugger) ---
    m_dockConsole = new QDockWidget(tr("Console"), this);
    m_dockConsole->setObjectName("DockConsole");
    m_dockConsole->setAllowedAreas(Qt::AllDockWidgetAreas);

    m_consoleWidget = new ConsoleWidget(m_dockConsole);
    m_dockConsole->setWidget(m_consoleWidget);

    // --- Registers dock (bottom right) ---
    m_dockRegisters = new QDockWidget(tr("Registers"), this);
    m_dockRegisters->setObjectName("DockRegisters");
    m_dockRegisters->setAllowedAreas(Qt::AllDockWidgetAreas);

    m_registerWidget = new RegisterWidget(m_dockRegisters);
    m_dockRegisters->setWidget(m_registerWidget);

    // --- Layout ---
    addDockWidget(Qt::LeftDockWidgetArea,   m_dockDebugger);
    addDockWidget(Qt::LeftDockWidgetArea,   m_dockConsole);
    splitDockWidget(m_dockDebugger, m_dockConsole, Qt::Vertical);
    addDockWidget(Qt::BottomDockWidgetArea, m_dockRegisters);

    // --- View menu toggles ---
    QList<QAction*> menuActions = menuBar()->actions();
    QMenu *vm = 0;
    for (int i = 0; i < menuActions.size(); ++i) {
        if (menuActions[i]->text() == tr("&View")) {
            vm = menuActions[i]->menu();
            break;
        }
    }
    if (vm) {
        vm->addAction(m_dockDebugger->toggleViewAction());
        vm->addAction(m_dockConsole->toggleViewAction());
        vm->addAction(m_dockRegisters->toggleViewAction());
    }
}

// ===========================================================================
// Thread lifecycle
// ===========================================================================

// ---------------------------------------------------------------------------
// startEmulatorThread()
//
// The emulator thread starts once and runs for the entire application
// lifetime.  It idles between sessions (showing the test frame) and only
// exits when requestShutdown() is called.
//
// Key design constraints reflected in the connections below:
//
//   1. m_emuThread->quit() is called ONLY from onEmulatorStateChanged() when
//      newState == StateShutdown.  This is the sole exit path from run().
//
//   2. The old stopped()→quit() connection is intentionally absent.
//      stopped() now fires on every return-to-idle transition, not just on
//      shutdown.  Connecting it to quit() would terminate the thread every
//      time the user stops a session — breaking the idle/reload workflow.
//
//   3. stateChanged(EmulatorCore::State) is the primary UI driver.  All
//      status-bar text and (future) button enable/disable logic lives in
//      onEmulatorStateChanged(), so there is one place to update.
// ---------------------------------------------------------------------------
void MainWindow::startEmulatorThread()
{
    m_emuCore->moveToThread(m_emuThread);

    connect(m_emuThread, SIGNAL(started()),
            m_emuCore,   SLOT(run()));

    connect(m_emuCore, SIGNAL(stateChanged(EmulatorCore::State)),
            this,      SLOT(onEmulatorStateChanged(EmulatorCore::State)));

    connect(m_emuCore, SIGNAL(speedChanged(int)),
            this,      SLOT(onSpeedChanged(int)));

    connect(m_emuCore, SIGNAL(error(QString)),
            this,      SLOT(onEmulatorError(QString)));

    // Core-originated console log lines (state transitions, etc.)
    // appendInfo is a public slot on ConsoleWidget; the connection is queued
    // automatically because the core lives on the emu thread.
    connect(m_emuCore,       SIGNAL(consoleMessage(QString)),
            m_consoleWidget, SLOT(appendInfo(QString)));

    // UART serial output from the BIOS → console widget (queued, cross-thread).
    // The core accumulates chars into lines and emits uartLine(QString); QString
    // is natively handled by Qt's queued connection machinery.
    connect(m_emuCore,       SIGNAL(uartLine(QString)),
            m_consoleWidget, SLOT(appendUartLine(QString)));

    // CPU fault diagnostics — illegal/unknown opcode → error or warning.
    // cpuFault(message, isIllegal): illegal → appendError, unimplemented → appendWarning.
    // We route both through a lambda-free helper by connecting to a slot on
    // the core itself that re-emits as the right ConsoleWidget slot.
    // Simplest approach: connect to appendError for illegal, appendWarning for
    // unimplemented.  Since Qt's old-style connect can't inspect bool args,
    // we connect to a single forwarding slot on MainWindow.
    connect(m_emuCore, SIGNAL(cpuFault(QString, bool)),
            this,      SLOT(onCpuFault(QString, bool)));

    // Bus unmapped access → warning in console.
    connect(m_emuCore,       SIGNAL(busUnmapped(QString)),
            m_consoleWidget, SLOT(appendWarning(QString)));

    // Tracer auto-stop (instruction limit reached) → reset the trace action
    // back to "Start Trace" so the user can start a new trace immediately.
    connect(m_emuCore, SIGNAL(traceAutoStopped(QString)),
            this,      SLOT(onTraceAutoStopped()));

    // Run-for condition met → pause and notify.
    connect(m_emuCore, SIGNAL(runForComplete()),
            this,      SLOT(onRunForComplete()));

    // Display: pipe frames into the canvas inside the panel.
    connect(m_emuCore,                    SIGNAL(frameReady(QByteArray)),
            m_emuPanel->displayWidget(),  SLOT(onFrameReady(QByteArray)));

    // Touch input: convert widget mouse events to Leapster coords and forward
    // to the core.  DirectConnection is safe: setTouchState() only writes
    // three QAtomicInts, the emulator thread reads them once per frame.
    connect(m_emuPanel->displayWidget(), SIGNAL(touchStateChanged(int,int,int)),
            m_emuCore,                   SLOT(setTouchState(int,int,int)),
            Qt::DirectConnection);

    // Hex viewer live refresh: repaint on every frame so RAM contents stay
    // current while running (reads are safe — BusDebugger only reads direct
    // memory regions, not MMIO).
    connect(m_emuCore,                                SIGNAL(frameReady(QByteArray)),
            m_debuggerWidget->hexViewer(),            SLOT(onFrameReady()));

    // Button enable/disable: panel listens to state changes directly.
    connect(m_emuCore,  SIGNAL(stateChanged(EmulatorCore::State)),
            m_emuPanel, SLOT(onStateChanged(EmulatorCore::State)));

    // Button clicks → core control slots.
    //
    // MUST use Qt::DirectConnection.  m_emuCore lives on m_emuThread, so
    // the default AutoConnection would queue these calls into m_emuThread's
    // event loop.  But EmulatorCore::run() is a blocking function that
    // occupies that event loop for the entire session — queued calls would
    // pile up and never execute.  The request*() methods are explicitly
    // designed to be called from the UI thread: they only write atomics and
    // wake condition variables, making DirectConnection safe.
    connect(m_emuPanel, SIGNAL(runClicked()),    m_emuCore, SLOT(requestRun()),    Qt::DirectConnection);
    connect(m_emuPanel, SIGNAL(pauseClicked()),  m_emuCore, SLOT(requestPause()),  Qt::DirectConnection);
    connect(m_emuPanel, SIGNAL(resumeClicked()), m_emuCore, SLOT(requestResume()), Qt::DirectConnection);
    connect(m_emuPanel, SIGNAL(stopClicked()),   m_emuCore, SLOT(requestStop()),   Qt::DirectConnection);
    connect(m_emuPanel, SIGNAL(stepClicked()),   m_emuCore, SLOT(requestStep()),   Qt::DirectConnection);
    connect(m_emuPanel, SIGNAL(resetClicked()),  m_emuCore, SLOT(requestReset()),  Qt::DirectConnection);

    // Register display: update on every step or frame.
    connect(m_emuCore,       SIGNAL(registersChanged(QMap<QString,quint32>)),
            m_registerWidget, SLOT(onRegistersChanged(QMap<QString,quint32>)));

    m_emuThread->start();
}

// ---------------------------------------------------------------------------
// stopEmulatorThread()
//
// Signals the core to exit run() and blocks until the OS thread finishes.
//
// requestShutdown() sets m_shutdownRequested and calls wakeAllConditions(),
// waking whichever CV the thread is sleeping on.  The thread checks the flag
// at every loop boundary and exits within at most one idle CV timeout
// (500 ms) or one frame-pacing sleep (16 ms).  The 3 s wait is generous.
//
// This function is idempotent: the isRunning() guard makes it safe to call
// from both closeEvent() and ~MainWindow().
// ---------------------------------------------------------------------------
void MainWindow::stopEmulatorThread()
{
    if (!m_emuThread->isRunning())
        return;

    m_emuCore->requestShutdown();

    // quit() tells the thread's event loop to exit once run() returns.
    // We call it here directly rather than relying on the queued
    // stateChanged(StateShutdown) signal, because wait() below blocks the
    // main-thread event loop — meaning queued signals from m_emuThread are
    // never delivered, so the quit() in onEmulatorStateChanged() never fires,
    // and wait() times out after 3 seconds every single close.
    m_emuThread->quit();

    if (!m_emuThread->wait(3000)) {
        if (m_consoleWidget)
            m_consoleWidget->appendError(
                tr("Emulator thread did not exit cleanly — forcing termination."));
        m_emuThread->terminate();
        m_emuThread->wait();
    }
}

// ===========================================================================
// Events
// ===========================================================================

void MainWindow::closeEvent(QCloseEvent *event)
{
    saveSettings();
    stopEmulatorThread();
    event->accept();
}

// ===========================================================================
// Keyboard control input
// ===========================================================================
//
// keyPressEvent()/keyReleaseEvent() just maintain m_heldKeys — the actual
// translation into a GIODataIn bitmask happens once per frame in
// onControlPollTick(), not here, so the emulator always sees a consistent
// snapshot of what's held rather than a stream of individual edits.
// ---------------------------------------------------------------------------

void MainWindow::keyPressEvent(QKeyEvent *event)
{
    if (!event->isAutoRepeat())
        m_heldKeys.insert(event->key());
    QMainWindow::keyPressEvent(event);
}

void MainWindow::keyReleaseEvent(QKeyEvent *event)
{
    if (!event->isAutoRepeat())
        m_heldKeys.remove(event->key());
    QMainWindow::keyReleaseEvent(event);
}

// ---------------------------------------------------------------------------
// onControlPollTick() — fires at ~60 Hz.
//
// Walks controlMap(), checks each button's key list against m_heldKeys, and
// ORs together the GIODataIn bits (via leapsterButtonBit()) for every button
// with at least one held key. Pushes the result straight to the core.
// ---------------------------------------------------------------------------
void MainWindow::onControlPollTick()
{
    const std::vector<std::vector<int> > &cmap = controlMap();
    unsigned int mask = 0;

    for (size_t b = 0; b < cmap.size(); ++b) {
        const std::vector<int> &keys = cmap[b];
        bool held = false;
        for (size_t i = 0; i < keys.size() && !held; ++i)
            held = m_heldKeys.contains(keys[i]);
        if (held)
            mask |= leapsterButtonBit(static_cast<LeapsterButton>(b));
    }

    m_emuCore->setButtonState(mask);
}

// ===========================================================================
// Emulator slots
// ===========================================================================

// ---------------------------------------------------------------------------
// onEmulatorStateChanged()
//
// Handles per-state UI updates that live in MainWindow rather than the panel:
//   - Status bar text
//   - Console log line
//   - Thread quit on StateShutdown (the ONLY place m_emuThread->quit() fires)
//
// Button enable/disable is handled entirely by EmulatorPanel::onStateChanged(),
// which is connected directly to EmulatorCore::stateChanged() in
// startEmulatorThread() and does not need to be called here.
// ---------------------------------------------------------------------------
void MainWindow::onEmulatorStateChanged(EmulatorCore::State newState)
{
    switch (newState)
    {
        case EmulatorCore::StateIdle:
            if (m_emuCore->hasBiosRom()) {
                if (m_emuCore->hasCartRom())
                    statusBar()->showMessage(tr("Ready \xe2\x80\x94 press Run to start."));
                else
                    statusBar()->showMessage(tr("BIOS loaded \xe2\x80\x94 load a cartridge ROM."));
            } else {
                statusBar()->showMessage(tr("Idle \xe2\x80\x94 load a BIOS ROM to begin."));
            }
            // Disarming always happens on stop; re-enable the Run For action.
            if (m_runForAction)
                m_runForAction->setEnabled(true);
            break;

        case EmulatorCore::StateRunning:
            statusBar()->showMessage(tr("Running | Emulation speed: ...%"));
            break;

        case EmulatorCore::StatePaused:
            statusBar()->showMessage(tr("Paused."));
            break;

        case EmulatorCore::StateStepping:
            statusBar()->showMessage(tr("Stepping..."));
            break;

        case EmulatorCore::StateShutdown:
            // run() has returned.  Tell the thread's event loop to exit so
            // m_emuThread->wait() in stopEmulatorThread() unblocks.
            m_emuThread->quit();
            break;
    }
}

void MainWindow::onEmulatorError(const QString &message)
{
    statusBar()->showMessage(tr("Error: %1").arg(message));
    m_consoleWidget->appendError(message);
}

void MainWindow::onSpeedChanged(int percent)
{
    // Only update the status bar if we're actually running — stale speed
    // signals queued before a pause/stop transition should be silently dropped.
    if (m_emuCore->state() != EmulatorCore::StateRunning)
        return;
    statusBar()->showMessage(
        tr("Running | Emulation speed: %1%").arg(percent));
}

void MainWindow::onCpuFault(const QString &message, bool isIllegal)
{
    // Illegal opcode (reserved encoding) → error (red).
    // Unknown/unimplemented opcode (extension group) → warning (amber).
    if (isIllegal)
        m_consoleWidget->appendError(message);
    else
        m_consoleWidget->appendWarning(message);
}

// ===========================================================================
// Settings persistence
// ===========================================================================

void MainWindow::saveSettings()
{
    QSettings s;
    s.beginGroup("MainWindow");
    s.setValue("geometry", saveGeometry());
    s.setValue("state",    saveState());
    s.endGroup();

    // Persist the reg-dump selection as a list of decimal offset integers.
    const std::vector<size_t> &rtd = Tracer::getRegsToDump();
    QList<QVariant> offList;
    for (size_t i = 0; i < rtd.size(); ++i)
        offList.append(static_cast<qulonglong>(rtd[i]));
    s.setValue("Tracer/regDumpOffsets", QVariant(offList));

    // Persist IRQ Handling Settings (Debug -> IRQ Handling Settings...).
    {
        const EmulatorCore::IrqWatchConfig &irqCfg = m_emuCore->irqWatchConfig();
        s.beginGroup("IrqWatch");
        s.setValue("notifyConsole", irqCfg.notifyConsole);
        s.setValue("pauseOnHit",    irqCfg.pauseOnHit);
        s.setValue("irqNumber",     static_cast<int>(irqCfg.irqNumber));
        s.endGroup();
    }

    // Persist the control mapping: one QVariantList of Qt::Key ints per
    // button, stored under Controls/button<N> (N = LeapsterButton value).
    s.beginGroup("Controls");
    const std::vector<std::vector<int> > &cmap = controlMap();
    for (size_t b = 0; b < cmap.size(); ++b) {
        QList<QVariant> keyList;
        for (size_t i = 0; i < cmap[b].size(); ++i)
            keyList.append(cmap[b][i]);
        s.setValue(QString("button%1").arg(static_cast<int>(b)), QVariant(keyList));
    }
    s.endGroup();
}

void MainWindow::loadSettings()
{
    QSettings s;
    s.beginGroup("MainWindow");
    const QByteArray geo   = s.value("geometry").toByteArray();
    const QByteArray state = s.value("state").toByteArray();
    s.endGroup();

    if (!geo.isEmpty())
        restoreGeometry(geo);

    if (!state.isEmpty()) // change to if (0) to force first run window sizing
        restoreState(state);
    else {
        QList<QDockWidget*> leftDocks;
        leftDocks << m_dockDebugger << m_dockConsole;

        QList<int> leftWidth;
        leftWidth << 600 << 600;

        QList<int> leftHeights;
        leftHeights << 450 << 200;

        QList<QDockWidget*> bottomDock;
        bottomDock << m_dockRegisters;

        QList<int> bottomHeight;
        bottomHeight << 450;

        resizeDocks(leftDocks, leftWidth,   Qt::Horizontal);
        resizeDocks(leftDocks, leftHeights, Qt::Vertical);
        resizeDocks(bottomDock, bottomHeight, Qt::Vertical);
    }

    // Restore reg-dump selection.  If the key is absent (first run) the
    // vector stays empty and Tracer::getRegsToDump() will return the built-in
    // defaults on first access.
    if (s.contains("Tracer/regDumpOffsets")) {
        QList<QVariant> offList = s.value("Tracer/regDumpOffsets").toList();
        std::vector<size_t> offsets;
        offsets.reserve(static_cast<size_t>(offList.size()));
        for (int i = 0; i < offList.size(); ++i)
            offsets.push_back(static_cast<size_t>(offList[i].toULongLong()));
        Tracer::setRegsToDump(offsets);
    }

    // Restore IRQ Handling Settings. If nothing was ever saved (first run),
    // the default-constructed IrqWatchConfig (disabled) is left in place.
    if (s.contains("IrqWatch/notifyConsole") || s.contains("IrqWatch/pauseOnHit")) {
        EmulatorCore::IrqWatchConfig irqCfg;
        s.beginGroup("IrqWatch");
        irqCfg.notifyConsole = s.value("notifyConsole", false).toBool();
        irqCfg.pauseOnHit    = s.value("pauseOnHit",    false).toBool();
        irqCfg.irqNumber     = s.value("irqNumber",     -1).toInt();
        s.endGroup();
        m_emuCore->setIrqWatchConfig(irqCfg);
    }

    // Restore the control mapping. If nothing was ever saved (first run),
    // seed the hardcoded defaults instead.
    s.beginGroup("Controls");
    if (s.contains("button0")) {
        std::vector<std::vector<int> > &cmap = controlMap();
        cmap.assign(static_cast<size_t>(ButtonCount), std::vector<int>());
        for (int b = 0; b < ButtonCount; ++b) {
            QList<QVariant> keyList = s.value(QString("button%1").arg(b)).toList();
            for (int i = 0; i < keyList.size(); ++i)
                cmap[static_cast<size_t>(b)].push_back(keyList[i].toInt());
        }
    } else {
        seedDefaultControlMap();
    }
    s.endGroup();
}

// ===========================================================================
// ROM loading
// ===========================================================================

// ---------------------------------------------------------------------------
// pauseForRomLoad() / resumeAfterRomLoad()
//
// ROM loads must not race with the emulation loop.  Safe states are IDLE and
// PAUSED.  If RUNNING, we pause first and spin-wait (≤16 ms).  If already
// IDLE or PAUSED we proceed directly without touching the core state.
//
// The before-state is returned so resumeAfterRomLoad() can restore exactly
// the state that existed before the load dialog opened — if we were RUNNING
// we resume, otherwise we leave the core alone.
// ---------------------------------------------------------------------------
static EmulatorCore::State pauseForRomLoad(EmulatorCore *core, QThread *thread)
{
    EmulatorCore::State before = core->state();
    if (before == EmulatorCore::StateRunning) {
        core->requestPause();
        while (!core->isPaused())
            thread->msleep(1);
    }
    return before;
}

static void resumeAfterRomLoad(EmulatorCore *core, EmulatorCore::State stateBefore)
{
    if (stateBefore == EmulatorCore::StateRunning)
        core->requestResume();
}

// ---------------------------------------------------------------------------
// onLoadBiosRom()
// ---------------------------------------------------------------------------
void MainWindow::onLoadBiosRom()
{
    EmulatorCore::State before = pauseForRomLoad(m_emuCore, m_emuThread);

    QString path = QFileDialog::getOpenFileName(
        this,
        tr("Load BIOS ROM"),
        QString(),
        tr("Leapster BIOS ROMs (*.bin *.rom);;All Files (*)")
    );

    if (path.isEmpty()) {
        resumeAfterRomLoad(m_emuCore, before);
        return;
    }

    if (!m_emuCore->loadBiosRom(path)) {
        QMessageBox::critical(this, tr("Load Failed"),
            tr("Could not load BIOS ROM.\nCheck the console for details."));
        resumeAfterRomLoad(m_emuCore, before);
        return;
    }

    const RomInfo &info = m_emuCore->biosRomInfo();
    QString identified = info.identified
        ? info.title
        : tr("Unknown ROM \xe2\x80\x94 defaults applied");

    // Update status bar to reflect new hasBiosRom() state.  stateChanged
    // will not fire again (the core is still IDLE/PAUSED), so we push a
    // fresh message manually.
    if (m_emuCore->isIdle()) {
        statusBar()->showMessage(
            m_emuCore->hasCartRom()
                ? tr("Ready \xe2\x80\x94 press Run to start.")
                : tr("BIOS loaded \xe2\x80\x94 load a cartridge ROM, or press Run to boot BIOS only."));
    }

    m_consoleWidget->appendInfo(
        tr("BIOS ROM: %1 (CRC32 %2, %3 bytes)")
            .arg(identified)
            .arg(QString::number(info.crc32, 16).toUpper())
            .arg(info.biosRomSize));

    if (info.identified) {
        m_consoleWidget->appendInfo(
            tr("Console: %1").arg(RomLoader::consoleTypeName(info.consoleType)));
        m_consoleWidget->appendInfo(
            tr("CPU %1 MHz, RAM %2 KB, Sys EEPROM %3 B")
                .arg(info.cpuSpeed / 1000000)
                .arg(info.ramSize / 1024)
                .arg(info.sysEepromSize));
    }

    resumeAfterRomLoad(m_emuCore, before);

    // ROM presence changed — refresh button states immediately.  The core
    // state has not changed (still IDLE or PAUSED), so stateChanged() won't
    // fire; we push the update manually.
    m_emuPanel->updateButtonStates(m_emuCore->state(),
                                   m_emuCore->hasBiosRom(),
                                   m_emuCore->hasCartRom());
}

// ---------------------------------------------------------------------------
// onLoadCartRom()
// ---------------------------------------------------------------------------
void MainWindow::onLoadCartRom()
{
    EmulatorCore::State before = pauseForRomLoad(m_emuCore, m_emuThread);

    QString path = QFileDialog::getOpenFileName(
        this,
        tr("Load Cartridge ROM"),
        QString(),
        tr("Leapster Cartridge ROMs (*.bin *.rom);;All Files (*)")
    );

    if (path.isEmpty()) {
        resumeAfterRomLoad(m_emuCore, before);
        return;
    }

    if (!m_emuCore->loadCartRom(path)) {
        QMessageBox::critical(this, tr("Load Failed"),
            tr("Could not load cartridge ROM.\nCheck the console for details."));
        resumeAfterRomLoad(m_emuCore, before);
        return;
    }

    const CartInfo &info = m_emuCore->cartRomInfo();

    if (m_emuCore->isIdle()) {
        statusBar()->showMessage(
            m_emuCore->hasBiosRom()
                ? tr("Ready \xe2\x80\x94 press Run to start.")
                : tr("Cartridge loaded \xe2\x80\x94 load a BIOS ROM."));
    }

    m_consoleWidget->appendInfo(
        tr("Cartridge ROM: %1 (%2 bytes, mapped at 0x80000000)")
            .arg(QFileInfo(info.path).fileName())
            .arg(info.size));

    resumeAfterRomLoad(m_emuCore, before);

    m_emuPanel->updateButtonStates(m_emuCore->state(),
                                   m_emuCore->hasBiosRom(),
                                   m_emuCore->hasCartRom());
}
// ===========================================================================
// Trace control
// ===========================================================================

// ---------------------------------------------------------------------------
// RunForDialog — modal dialog for "Run For / Until..." (Debug menu).
//
// Stripped-down variant of TraceSettingsDialog: no trace file, no register
// dump, no loop compression, no "pause on end" (always pauses on end).
//
//   Instruction exec limit (0 = unlimited):
//   [ spinbox                         ]
//
//   [x] Run until Nth occurrence of:
//       [N spinbox]  th occurrence of:
//       ( ) PC value:             [ hex edit  ]
//       ( ) Instruction beginning:[ text edit ]
//       ( ) Memory address:       [ hex edit  ]
//             [ ] On read   [ ] On write
//             [ ] Require write value (32-bit hex): [ hex edit ]
//
// The memory condition (added because IRQ-based pausing turned out not to
// be useful for BIOS-boot tracing — see EmulatorCore's IRQ Handling
// Settings comment) always fires on the *first* qualifying access rather
// than an Nth occurrence; the "N spinbox" above is disabled when it's
// selected. It pauses once the current instruction fully retires (see
// Cpu::setRunForMemCondition()), so PC lands on the instruction right
// after whichever one touched the address — ready to start a trace from.
//
//                                          [OK]  [Cancel]
// ---------------------------------------------------------------------------
class RunForDialog : public QDialog
{
    Q_OBJECT
public:
    explicit RunForDialog(QWidget *parent = 0)
        : QDialog(parent)
    {
        setWindowTitle(tr("Run For / Until..."));
        setMinimumWidth(460);

        // -----------------------------------------------------------------------
        // Always-on: instruction limit spinbox
        // -----------------------------------------------------------------------
        QLabel *limitLabel = new QLabel(
            tr("Instruction exec limit (0 = unlimited):"), this);

        m_limitSpin = new QSpinBox(this);
        m_limitSpin->setRange(0, 2000000000);
        m_limitSpin->setValue(0);
        m_limitSpin->setMinimumWidth(220);
        m_limitSpin->setSpecialValueText(tr("0 (unlimited)"));

        // -----------------------------------------------------------------------
        // Optional: occurrence condition (enabled by checkbox)
        // -----------------------------------------------------------------------
        m_chkOccurrence = new QCheckBox(tr("Run until"), this);

        m_occurrenceN = new QSpinBox(this);
        m_occurrenceN->setRange(1, 2000000000);
        m_occurrenceN->setValue(1);
        m_occurrenceN->setFixedWidth(70);
        m_occurrenceN->setEnabled(false);

        m_labelOccSuffix = new QLabel(tr("th occurrence of:"), this);
        m_labelOccSuffix->setEnabled(false);

        m_radioPC = new QRadioButton(tr("PC value:"), this);
        m_radioPC->setChecked(true);
        m_radioPC->setEnabled(false);

        m_pcEdit = new QLineEdit(this);
        m_pcEdit->setPlaceholderText(tr("e.g. 4002B8A2"));
        m_pcEdit->setFixedWidth(140);
        m_pcEdit->setEnabled(false);

        m_radioMnemonic = new QRadioButton(tr("Instruction beginning:"), this);
        m_radioMnemonic->setEnabled(false);

        m_mnemonicEdit = new QLineEdit(this);
        m_mnemonicEdit->setPlaceholderText(tr("e.g. MOV"));
        m_mnemonicEdit->setFixedWidth(140);
        m_mnemonicEdit->setEnabled(false);

        m_radioMem = new QRadioButton(tr("Memory address:"), this);
        m_radioMem->setEnabled(false);

        m_memAddrEdit = new QLineEdit(this);
        m_memAddrEdit->setPlaceholderText(tr("e.g. 3C000100"));
        m_memAddrEdit->setFixedWidth(140);
        m_memAddrEdit->setEnabled(false);

        m_chkMemOnRead = new QCheckBox(tr("On read"), this);
        m_chkMemOnRead->setEnabled(false);

        m_chkMemOnWrite = new QCheckBox(tr("On write"), this);
        m_chkMemOnWrite->setEnabled(false);

        m_chkMemEnforceValue = new QCheckBox(tr("Require write value (32-bit hex):"), this);
        m_chkMemEnforceValue->setEnabled(false);

        m_memValueEdit = new QLineEdit(this);
        m_memValueEdit->setPlaceholderText(tr("as shown in hex editor, e.g. 1B2A3C4D"));
        m_memValueEdit->setFixedWidth(200);
        m_memValueEdit->setEnabled(false);

        m_subGroup = new QButtonGroup(this);
        m_subGroup->addButton(m_radioPC,       0);
        m_subGroup->addButton(m_radioMnemonic, 1);
        m_subGroup->addButton(m_radioMem,      2);

        QDialogButtonBox *buttons = new QDialogButtonBox(
            QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
            Qt::Horizontal, this);

        // -----------------------------------------------------------------------
        // Layout
        // -----------------------------------------------------------------------
        QVBoxLayout *root = new QVBoxLayout(this);
        root->setSpacing(8);
        root->setContentsMargins(12, 12, 12, 12);

        root->addWidget(limitLabel);
        {
            QHBoxLayout *row = new QHBoxLayout();
            row->addSpacing(4);
            row->addWidget(m_limitSpin);
            row->addStretch();
            root->addLayout(row);
        }

        root->addSpacing(6);

        {
            QHBoxLayout *row = new QHBoxLayout();
            row->setSpacing(6);
            row->addWidget(m_chkOccurrence);
            row->addWidget(m_occurrenceN);
            row->addWidget(m_labelOccSuffix);
            row->addStretch();
            root->addLayout(row);
        }

        {
            QHBoxLayout *row = new QHBoxLayout();
            row->addSpacing(24);
            row->addWidget(m_radioPC);
            row->addWidget(m_pcEdit);
            row->addStretch();
            root->addLayout(row);
        }

        {
            QHBoxLayout *row = new QHBoxLayout();
            row->addSpacing(24);
            row->addWidget(m_radioMnemonic);
            row->addWidget(m_mnemonicEdit);
            row->addStretch();
            root->addLayout(row);
        }

        {
            QHBoxLayout *row = new QHBoxLayout();
            row->addSpacing(24);
            row->addWidget(m_radioMem);
            row->addWidget(m_memAddrEdit);
            row->addStretch();
            root->addLayout(row);
        }

        {
            QHBoxLayout *row = new QHBoxLayout();
            row->addSpacing(48);
            row->addWidget(m_chkMemOnRead);
            row->addWidget(m_chkMemOnWrite);
            row->addStretch();
            root->addLayout(row);
        }

        {
            QHBoxLayout *row = new QHBoxLayout();
            row->addSpacing(48);
            row->addWidget(m_chkMemEnforceValue);
            row->addWidget(m_memValueEdit);
            row->addStretch();
            root->addLayout(row);
        }

        root->addSpacing(4);
        root->addWidget(buttons);

        // -----------------------------------------------------------------------
        // Connections
        // -----------------------------------------------------------------------
        connect(m_chkOccurrence, SIGNAL(toggled(bool)),
                this,            SLOT(onOccurrenceToggled(bool)));
        connect(m_radioPC,       SIGNAL(toggled(bool)),
                this,            SLOT(onSubModeChanged()));
        connect(m_radioMnemonic, SIGNAL(toggled(bool)),
                this,            SLOT(onSubModeChanged()));
        connect(m_radioMem,      SIGNAL(toggled(bool)),
                this,            SLOT(onSubModeChanged()));
        connect(m_chkMemOnWrite, SIGNAL(toggled(bool)),
                this,            SLOT(onSubModeChanged()));
        connect(m_chkMemEnforceValue, SIGNAL(toggled(bool)),
                this,                 SLOT(onSubModeChanged()));
        connect(buttons, SIGNAL(accepted()), this, SLOT(onAccept()));
        connect(buttons, SIGNAL(rejected()), this, SLOT(reject()));
    }

    EmulatorCore::RunForConfig config() const { return m_cfg; }

private slots:
    void onOccurrenceToggled(bool checked)
    {
        m_radioPC->setEnabled(checked);
        m_radioMnemonic->setEnabled(checked);
        m_radioMem->setEnabled(checked);
        onSubModeChanged(); // re-derive every dependent widget's enabled state below
    }

    void onSubModeChanged()
    {
        bool occ    = m_chkOccurrence->isChecked();
        bool isPC   = m_radioPC->isChecked();
        bool isMnem = m_radioMnemonic->isChecked();
        bool isMem  = m_radioMem->isChecked();

        // "Nth occurrence" only applies to the PC/mnemonic conditions — the
        // memory condition always fires on the first qualifying access.
        m_occurrenceN->setEnabled(occ && !isMem);
        m_labelOccSuffix->setEnabled(occ && !isMem);

        m_pcEdit->setEnabled(occ && isPC);
        m_mnemonicEdit->setEnabled(occ && isMnem);

        m_memAddrEdit->setEnabled(occ && isMem);
        m_chkMemOnRead->setEnabled(occ && isMem);
        m_chkMemOnWrite->setEnabled(occ && isMem);

        bool memValueUsable = occ && isMem && m_chkMemOnWrite->isChecked();
        m_chkMemEnforceValue->setEnabled(memValueUsable);
        m_memValueEdit->setEnabled(memValueUsable && m_chkMemEnforceValue->isChecked());
    }

    void onAccept()
    {
        m_cfg = EmulatorCore::RunForConfig();

        m_cfg.maxInsns = static_cast<uint64_t>(m_limitSpin->value());

        if (m_chkOccurrence->isChecked()) {
            uint32_t n = static_cast<uint32_t>(m_occurrenceN->value());
            if (m_radioPC->isChecked()) {
                QString pcStr = m_pcEdit->text().trimmed();
                if (pcStr.isEmpty()) {
                    QMessageBox::warning(this, tr("Input Required"),
                        tr("Please enter a PC value, or uncheck \"Run until\"."));
                    return;
                }
                bool ok = false;
                uint32_t pc = pcStr.toUInt(&ok, 16);
                if (!ok) {
                    QMessageBox::warning(this, tr("Invalid PC"),
                        tr("PC value must be a hexadecimal number (e.g. 4002B8A2)."));
                    return;
                }
                m_cfg.useEndPC   = true;
                m_cfg.endPC      = pc;
                m_cfg.endPCCount = n;
            } else if (m_radioMnemonic->isChecked()) {
                QString prefix = m_mnemonicEdit->text().trimmed();
                if (prefix.isEmpty()) {
                    QMessageBox::warning(this, tr("Input Required"),
                        tr("Please enter an instruction prefix (e.g. MOV), or uncheck \"Run until\"."));
                    return;
                }
                m_cfg.useEndMnemonic   = true;
                m_cfg.endMnemonic      = prefix;
                m_cfg.endMnemonicCount = n;
            } else {
                QString addrStr = m_memAddrEdit->text().trimmed();
                if (addrStr.isEmpty()) {
                    QMessageBox::warning(this, tr("Input Required"),
                        tr("Please enter a memory address, or uncheck \"Run until\"."));
                    return;
                }
                bool aok = false;
                uint32_t addr = addrStr.toUInt(&aok, 16);
                if (!aok) {
                    QMessageBox::warning(this, tr("Invalid Address"),
                        tr("Address must be a hexadecimal number (e.g. 3C000100)."));
                    return;
                }

                bool onRead  = m_chkMemOnRead->isChecked();
                bool onWrite = m_chkMemOnWrite->isChecked();
                if (!onRead && !onWrite) {
                    QMessageBox::warning(this, tr("Access Type Required"),
                        tr("Check \"On read\" and/or \"On write\" for the memory condition."));
                    return;
                }

                bool enforceValue = onWrite && m_chkMemEnforceValue->isChecked();
                uint32_t value = 0;
                if (enforceValue) {
                    QString valStr = m_memValueEdit->text().trimmed();
                    if (valStr.isEmpty()) {
                        QMessageBox::warning(this, tr("Input Required"),
                            tr("Please enter the 32-bit value to require, or uncheck "
                               "\"Require write value\"."));
                        return;
                    }
                    bool vok = false;
                    value = valStr.toUInt(&vok, 16);
                    if (!vok || valStr.size() > 8) {
                        QMessageBox::warning(this, tr("Invalid Value"),
                            tr("Value must be a 32-bit hexadecimal number (e.g. 1B2A3C4D), "
                               "entered exactly as it would be displayed in the hex editor "
                               "(left-to-right = ascending address, not the little-endian "
                               "register value)."));
                        return;
                    }
                }

                m_cfg.useEndMem          = true;
                m_cfg.endMemAddr         = addr;
                m_cfg.endMemOnRead       = onRead;
                m_cfg.endMemOnWrite      = onWrite;
                m_cfg.endMemEnforceValue = enforceValue;
                m_cfg.endMemValue        = value;
            }
        }

        // Require at least one condition to be set so the user can't
        // accidentally arm an unlimited no-condition run-for.
        if (m_cfg.maxInsns == 0 && !m_cfg.useEndPC && !m_cfg.useEndMnemonic && !m_cfg.useEndMem) {
            QMessageBox::warning(this, tr("No Condition"),
                tr("Please set an instruction limit or enable the \"Run until\" condition."));
            return;
        }

        accept();
    }

private:
    QSpinBox     *m_limitSpin;
    QCheckBox    *m_chkOccurrence;
    QSpinBox     *m_occurrenceN;
    QLabel       *m_labelOccSuffix;
    QButtonGroup *m_subGroup;
    QRadioButton *m_radioPC;
    QLineEdit    *m_pcEdit;
    QRadioButton *m_radioMnemonic;
    QLineEdit    *m_mnemonicEdit;
    QRadioButton *m_radioMem;
    QLineEdit    *m_memAddrEdit;
    QCheckBox    *m_chkMemOnRead;
    QCheckBox    *m_chkMemOnWrite;
    QCheckBox    *m_chkMemEnforceValue;
    QLineEdit    *m_memValueEdit;

    EmulatorCore::RunForConfig m_cfg;
};

// ---------------------------------------------------------------------------
// WatchpointDialog — modal dialog for "Add Watchpoint..." (Debug menu).
//
//   Address (hex):
//   [ QLineEdit — e.g. 3C000100           ]
//
//   [x] Notify on reads
//   [x] Notify on writes
//
//                                          [OK]  [Cancel]
// ---------------------------------------------------------------------------
class WatchpointDialog : public QDialog
{
    Q_OBJECT
public:
    explicit WatchpointDialog(QWidget *parent = 0)
        : QDialog(parent)
    {
        setWindowTitle(tr("Add Watchpoint"));
        setMinimumWidth(320);

        QLabel *addrLabel = new QLabel(tr("Address (hex):"), this);

        m_addrEdit = new QLineEdit(this);
        m_addrEdit->setPlaceholderText(tr("e.g. 3C000100"));
        m_addrEdit->setMinimumWidth(180);

        m_chkRead  = new QCheckBox(tr("Notify on reads"),  this);
        m_chkWrite = new QCheckBox(tr("Notify on writes"), this);
        m_chkRead->setChecked(true);
        m_chkWrite->setChecked(true);

        QDialogButtonBox *buttons = new QDialogButtonBox(
            QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
            Qt::Horizontal, this);

        QVBoxLayout *root = new QVBoxLayout(this);
        root->setSpacing(8);
        root->setContentsMargins(12, 12, 12, 12);

        QHBoxLayout *addrRow = new QHBoxLayout();
        addrRow->addWidget(addrLabel);
        addrRow->addWidget(m_addrEdit, 1);

        root->addLayout(addrRow);
        root->addWidget(m_chkRead);
        root->addWidget(m_chkWrite);
        root->addSpacing(4);
        root->addWidget(buttons);

        connect(buttons, SIGNAL(accepted()), this, SLOT(onOk()));
        connect(buttons, SIGNAL(rejected()), this, SLOT(reject()));
    }

    uint32_t address()  const { return m_address; }
    bool     onRead()   const { return m_chkRead->isChecked(); }
    bool     onWrite()  const { return m_chkWrite->isChecked(); }

private slots:
    void onOk()
    {
        bool ok = false;
        m_address = m_addrEdit->text().trimmed().toUInt(&ok, 16);
        if (!ok) {
            QMessageBox::warning(this, tr("Invalid Address"),
                tr("Please enter a valid hexadecimal address (e.g. 3C000100)."));
            return;
        }
        if (!m_chkRead->isChecked() && !m_chkWrite->isChecked()) {
            QMessageBox::warning(this, tr("No Access Type Selected"),
                tr("Please check at least one of \"Notify on reads\" or \"Notify on writes\"."));
            return;
        }
        accept();
    }

private:
    QLineEdit *m_addrEdit;
    QCheckBox *m_chkRead;
    QCheckBox *m_chkWrite;
    uint32_t   m_address;
};

// ---------------------------------------------------------------------------
// IrqHandlingSettingsDialog — modal dialog for "IRQ Handling Settings..."
// (Debug menu).
//
//   [ ] Notify of specified IRQ in console
//   [ ] Pause emulation when specified IRQ fires
//
//   IRQ to check (enter -1 to check for all IRQs): [ e.g. 25 ]
//
//                                          [OK]  [Cancel]
//
// Unlike WatchpointDialog this is a persistent settings dialog (like
// RegDumpSettingsDialog / TraceSettingsDialog) rather than a one-shot
// arm/disarm action: it always opens pre-filled with the emulator's current
// EmulatorCore::IrqWatchConfig, and OK applies + persists whatever is set —
// including both boxes left unchecked, which simply turns the feature off.
// ---------------------------------------------------------------------------
class IrqHandlingSettingsDialog : public QDialog
{
    Q_OBJECT
public:
    explicit IrqHandlingSettingsDialog(const EmulatorCore::IrqWatchConfig &current,
                                        QWidget *parent = 0)
        : QDialog(parent)
    {
        setWindowTitle(tr("IRQ Handling Settings"));
        setMinimumWidth(360);

        m_chkNotify = new QCheckBox(tr("Notify of specified IRQ in console"), this);
        m_chkPause  = new QCheckBox(tr("Pause emulation when specified IRQ fires"), this);
        m_chkNotify->setChecked(current.notifyConsole);
        m_chkPause->setChecked(current.pauseOnHit);

        QLabel *irqLabel = new QLabel(
            tr("IRQ to check (enter -1 to check for all IRQs):"), this);

        m_irqEdit = new QLineEdit(this);
        m_irqEdit->setPlaceholderText(tr("e.g. 25"));
        m_irqEdit->setValidator(new QIntValidator(-1, 31, m_irqEdit));
        m_irqEdit->setText(QString::number(current.irqNumber));
        m_irqEdit->setMinimumWidth(80);

        QDialogButtonBox *buttons = new QDialogButtonBox(
            QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
            Qt::Horizontal, this);

        QVBoxLayout *root = new QVBoxLayout(this);
        root->setSpacing(8);
        root->setContentsMargins(12, 12, 12, 12);

        root->addWidget(m_chkNotify);
        root->addWidget(m_chkPause);

        QHBoxLayout *irqRow = new QHBoxLayout();
        irqRow->addWidget(irqLabel);
        irqRow->addWidget(m_irqEdit);
        irqRow->addStretch();
        root->addLayout(irqRow);

        root->addSpacing(4);
        root->addWidget(buttons);

        connect(buttons, SIGNAL(accepted()), this, SLOT(onOk()));
        connect(buttons, SIGNAL(rejected()), this, SLOT(reject()));
    }

    const EmulatorCore::IrqWatchConfig &config() const { return m_result; }

private slots:
    void onOk()
    {
        bool ok = false;
        int32_t irqNumber = m_irqEdit->text().trimmed().toInt(&ok, 10);
        if (!ok || irqNumber < -1) {
            QMessageBox::warning(this, tr("Invalid IRQ Number"),
                tr("Please enter a valid IRQ number (0 or higher), or -1 to check for all IRQs."));
            return;
        }

        m_result.notifyConsole = m_chkNotify->isChecked();
        m_result.pauseOnHit    = m_chkPause->isChecked();
        m_result.irqNumber     = irqNumber;
        accept();
    }

private:
    QCheckBox *m_chkNotify;
    QCheckBox *m_chkPause;
    QLineEdit *m_irqEdit;
    EmulatorCore::IrqWatchConfig m_result;
};

// ---------------------------------------------------------------------------
// BusDumpDialog — modal dialog for "Dump System Bus Portion..." (Debug menu).
//
// Shown after the save-file dialog has already produced a destination path.
//
//   Start address: [ QLineEdit — e.g. 0x3C000000            ]
//
//   (*) Length:      ( ) End address:
//   [ QLineEdit — e.g. 0x100000                              ]
//
//                                          [OK]  [Cancel]
//
// The single value edit is shared between the two modes; its placeholder
// text swaps to reflect whichever radio button is currently selected.
// ---------------------------------------------------------------------------
class BusDumpDialog : public QDialog
{
    Q_OBJECT
public:
    explicit BusDumpDialog(QWidget *parent = 0)
        : QDialog(parent)
        , m_start(0)
        , m_length(0)
    {
        setWindowTitle(tr("Bus Portion Dump Settings"));
        setMinimumWidth(340);

        QLabel *startLabel = new QLabel(tr("Start address:"), this);
        m_startEdit = new QLineEdit(this);
        m_startEdit->setPlaceholderText(tr("e.g. 0x3C000000"));
        m_startEdit->setMinimumWidth(180);

        m_radioLength = new QRadioButton(tr("Length:"), this);
        m_radioEnd    = new QRadioButton(tr("End address:"), this);
        m_radioLength->setChecked(true);

        m_modeGroup = new QButtonGroup(this);
        m_modeGroup->addButton(m_radioLength, 0);
        m_modeGroup->addButton(m_radioEnd,    1);

        m_valueEdit = new QLineEdit(this);
        m_valueEdit->setPlaceholderText(tr("e.g. 0x100000"));
        m_valueEdit->setMinimumWidth(180);

        QDialogButtonBox *buttons = new QDialogButtonBox(
            QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
            Qt::Horizontal, this);

        QVBoxLayout *root = new QVBoxLayout(this);
        root->setSpacing(8);
        root->setContentsMargins(12, 12, 12, 12);

        QHBoxLayout *startRow = new QHBoxLayout();
        startRow->addWidget(startLabel);
        startRow->addWidget(m_startEdit, 1);
        root->addLayout(startRow);

        root->addSpacing(6);

        QHBoxLayout *modeRow = new QHBoxLayout();
        modeRow->addWidget(m_radioLength);
        modeRow->addSpacing(16);
        modeRow->addWidget(m_radioEnd);
        modeRow->addStretch();
        root->addLayout(modeRow);

        QHBoxLayout *valueRow = new QHBoxLayout();
        valueRow->addWidget(m_valueEdit, 1);
        root->addLayout(valueRow);

        root->addSpacing(4);
        root->addWidget(buttons);

        connect(m_radioLength, SIGNAL(toggled(bool)), this, SLOT(onModeChanged()));
        connect(buttons, SIGNAL(accepted()), this, SLOT(onOk()));
        connect(buttons, SIGNAL(rejected()), this, SLOT(reject()));

        onModeChanged();
    }

    uint32_t startAddress() const { return m_start; }
    uint32_t length()       const { return m_length; }

private slots:
    void onModeChanged()
    {
        m_valueEdit->setPlaceholderText(
            m_radioLength->isChecked() ? tr("e.g. 0x100000") : tr("e.g. 0x3C0FFFFF"));
    }

    void onOk()
    {
        // Accept an optional "0x"/"0X" prefix on both fields.
        QString startStr = m_startEdit->text().trimmed();
        if (startStr.startsWith("0x", Qt::CaseInsensitive))
            startStr.remove(0, 2);

        QString valueStr = m_valueEdit->text().trimmed();
        if (valueStr.startsWith("0x", Qt::CaseInsensitive))
            valueStr.remove(0, 2);

        if (startStr.isEmpty() || valueStr.isEmpty()) {
            QMessageBox::warning(this, tr("Input Required"),
                tr("Please enter a start address and a length or end address."));
            return;
        }

        bool ok = false;
        quint64 start = startStr.toULongLong(&ok, 16);
        if (!ok || start > 0xFFFFFFFFULL) {
            QMessageBox::warning(this, tr("Invalid Start Address"),
                tr("Start address must be a 32-bit hexadecimal value (e.g. 0x3C000000)."));
            return;
        }

        quint64 length = 0;
        if (m_radioLength->isChecked()) {
            length = valueStr.toULongLong(&ok, 16);
            if (!ok) {
                QMessageBox::warning(this, tr("Invalid Length"),
                    tr("Length must be a hexadecimal value (e.g. 0x100000)."));
                return;
            }
        } else {
            quint64 end = valueStr.toULongLong(&ok, 16);
            if (!ok || end > 0xFFFFFFFFULL) {
                QMessageBox::warning(this, tr("Invalid End Address"),
                    tr("End address must be a 32-bit hexadecimal value (e.g. 0x3C0FFFFF)."));
                return;
            }
            if (end < start) {
                QMessageBox::warning(this, tr("Invalid Range"),
                    tr("End address must not be before the start address."));
                return;
            }
            length = end - start + 1;
        }

        if (length == 0) {
            QMessageBox::warning(this, tr("Invalid Length"),
                tr("The dump length must be at least 1 byte."));
            return;
        }

        // Clamp so the range never wraps past the top of the 32-bit address
        // space (readBlock() would otherwise stop early and leave the tail
        // of the file undefined).
        quint64 maxLength = 0x100000000ULL - start;
        if (length > maxLength) {
            QMessageBox::information(this, tr("Range Clamped"),
                tr("The requested range extends past the top of the address "
                   "space (0xFFFFFFFF). It will be clamped to %1 bytes.")
                    .arg(maxLength));
            length = maxLength;
        }

        // Large dumps are read one byte at a time on the UI thread (see
        // BusDebugger::readBlock) — warn before doing anything that could
        // make the UI appear to hang for several seconds.
        const quint64 kWarnThreshold = 16 * 1024 * 1024; // 16 MB
        if (length > kWarnThreshold) {
            QMessageBox::StandardButton reply = QMessageBox::question(
                this, tr("Large Dump"),
                tr("This will read %1 bytes from the bus, which may take a "
                   "while and briefly freeze the UI. Continue?").arg(length),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (reply != QMessageBox::Yes)
                return;
        }

        m_start  = static_cast<uint32_t>(start);
        m_length = static_cast<uint32_t>(length);
        accept();
    }

private:
    QLineEdit    *m_startEdit;
    QLineEdit    *m_valueEdit;
    QRadioButton *m_radioLength;
    QRadioButton *m_radioEnd;
    QButtonGroup *m_modeGroup;

    uint32_t m_start;
    uint32_t m_length;
};

// ---------------------------------------------------------------------------
// onWatchpointAction() — Debug → Add Watchpoint... / Delete Watchpoint...
// ---------------------------------------------------------------------------
void MainWindow::onWatchpointAction()
{
    if (m_emuCore->watchpointActive()) {
        m_emuCore->clearWatchpoint();
        if (m_watchpointAction)
            m_watchpointAction->setText(tr("&Add Watchpoint..."));
        m_consoleWidget->appendLine(tr("[Watchpoint] Watchpoint cleared."));
        return;
    }

    WatchpointDialog dlg(this);
    if (dlg.exec() != QDialog::Accepted)
        return;

    m_emuCore->setWatchpoint(dlg.address(), dlg.onRead(), dlg.onWrite());

    if (m_watchpointAction)
        m_watchpointAction->setText(tr("&Delete Watchpoint..."));

    QStringList types;
    if (dlg.onRead())  types << tr("reads");
    if (dlg.onWrite()) types << tr("writes");
    m_consoleWidget->appendLine(
        QString("[Watchpoint] Watching address 0x%1 for %2.")
            .arg(dlg.address(), 8, 16, QChar('0'))
            .arg(types.join(tr(" and "))));
}

// ---------------------------------------------------------------------------
// onIrqHandlingSettings() — Debug → IRQ Handling Settings...
// ---------------------------------------------------------------------------
void MainWindow::onIrqHandlingSettings()
{
    IrqHandlingSettingsDialog dlg(m_emuCore->irqWatchConfig(), this);
    if (dlg.exec() != QDialog::Accepted)
        return;

    const EmulatorCore::IrqWatchConfig &cfg = dlg.config();
    m_emuCore->setIrqWatchConfig(cfg);
    saveSettings(); // persist the new selection immediately

    QString irqDesc = (cfg.irqNumber < 0)
        ? tr("all IRQs")
        : tr("IRQ %1").arg(cfg.irqNumber);

    QStringList behaviors;
    if (cfg.notifyConsole) behaviors << tr("notify in console");
    if (cfg.pauseOnHit)    behaviors << tr("pause emulation");

    if (behaviors.isEmpty()) {
        m_consoleWidget->appendLine(
            tr("[IRQ Watch] Disabled (neither notify nor pause selected)."));
    } else {
        m_consoleWidget->appendLine(
            QString("[IRQ Watch] Watching %1 \xe2\x80\x94 will %2.")
                .arg(irqDesc)
                .arg(behaviors.join(tr(" and "))));
    }
}

// ---------------------------------------------------------------------------
// onDumpBusPortion() — Debug → Dump System Bus Portion...
//
// 1. Ask for a destination file (raw binary). Cancel here means no action.
// 2. Ask for the address range via BusDumpDialog. Cancel here also means
//    no action — and the destination file is left untouched.
// 3. Read the range through BusDebugger::readBlock() (same helper used by
//    the hex viewer) and write the bytes out verbatim.
//
// Reads of unmapped or write-only addresses fall back to whatever
// Bus::read8() returns for them (0xFF for unmapped; the MMIO handler's own
// idea of "read" for anything else) — no special-casing needed here.
// ---------------------------------------------------------------------------
void MainWindow::onDumpBusPortion()
{
    QString filePath = QFileDialog::getSaveFileName(
        this, tr("Dump System Bus Portion..."), QString(),
        tr("Raw Binary Files (*.bin);;All Files (*)"));
    if (filePath.isEmpty())
        return; // Dialog closed or Cancel pressed.

    BusDumpDialog dlg(this);
    if (dlg.exec() != QDialog::Accepted)
        return;

    uint32_t start  = dlg.startAddress();
    uint32_t length = dlg.length();

    QByteArray data = m_busDebugger->readBlock(start, length);

    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, tr("Dump Failed"),
            tr("Could not open file for writing:\n%1").arg(filePath));
        return;
    }

    qint64 written = file.write(data);
    file.close();

    if (written != data.size()) {
        QMessageBox::warning(this, tr("Dump Failed"),
            tr("Error writing to file:\n%1").arg(filePath));
        return;
    }

    m_consoleWidget->appendLine(
        QString("[Bus Dump] Wrote %1 bytes from 0x%2\xe2\x80\x93""0x%3 to %4")
            .arg(data.size())
            .arg(start,               8, 16, QChar('0'))
            .arg(start + length - 1,  8, 16, QChar('0'))
            .arg(QFileInfo(filePath).fileName()));
}

// ---------------------------------------------------------------------------
// onRunFor() — Debug → Run For / Until...
//
// Shows the RunForDialog, arms the condition, then resumes (or starts) the
// emulator so it runs until the condition fires and auto-pauses.
// ---------------------------------------------------------------------------
void MainWindow::onRunFor()
{
    if (!m_emuCore->hasBiosRom()) {
        QMessageBox::warning(this, tr("No BIOS Loaded"),
            tr("Load a BIOS ROM before using Run For / Until."));
        return;
    }

    RunForDialog dlg(this);
    if (dlg.exec() != QDialog::Accepted)
        return;

    EmulatorCore::RunForConfig cfg = dlg.config();

    // Pause briefly to install the config without racing the run loop,
    // exactly as startTrace() does.
    EmulatorCore::State before = pauseForRomLoad(m_emuCore, m_emuThread);

    m_emuCore->startRunFor(cfg);

    // Start/resume the emulator as needed.
    if (before == EmulatorCore::StateIdle) {
        // Not running yet — start it (run-for check fires once RUNNING).
        m_emuCore->requestRun();
    } else if (before == EmulatorCore::StatePaused) {
        // Was paused — pauseForRomLoad did nothing, so we resume explicitly.
        m_emuCore->requestResume();
    } else {
        // Was running — pauseForRomLoad paused it; resume via the helper.
        resumeAfterRomLoad(m_emuCore, before);
    }

    m_consoleWidget->appendInfo(tr("[RunFor] Condition armed — running until condition is met."));
    if (m_runForAction)
        m_runForAction->setEnabled(false);
}

// ---------------------------------------------------------------------------
// onRunForComplete() — run-for condition was met; emulator is pausing.
//
// The core has already set m_pauseRequested before emitting this signal, so
// the emulator will transition to StatePaused on its own.  Here we just
// update the UI and re-enable the action.
// ---------------------------------------------------------------------------
void MainWindow::onRunForComplete()
{
    m_consoleWidget->appendInfo(tr("[RunFor] Condition reached — emulator pausing."));
    statusBar()->showMessage(tr("Run For / Until condition reached — paused."));
    if (m_runForAction)
        m_runForAction->setEnabled(true);
}

// ---------------------------------------------------------------------------
// TraceSettingsDialog — modal dialog for configuring a trace session.
//
// New layout:
//
//   Max instructions (0 = unlimited):
//   [ spinbox                        ]
//
//   [x] Trace until Nth occurrence of:
//       [N spinbox]  th occurrence of:
//       ( ) PC value:            [ hex edit  ]
//       ( ) Instruction beginning: [ text edit ]
//
//   [x] Pause emulation when end condition is reached
//   [x] Dump register values at every instruction
//                                         [OK]  [Cancel]
//
// The limit spinbox is always active and is used as a hard safe-guard cap
// even when an occurrence condition is selected.  The occurrence section is
// enabled only when its checkbox is ticked.
// ---------------------------------------------------------------------------
class TraceSettingsDialog : public QDialog
{
    Q_OBJECT
public:
    explicit TraceSettingsDialog(QWidget *parent = 0)
        : QDialog(parent)
    {
        setWindowTitle(tr("Trace Settings"));
        setMinimumWidth(460);

        // -----------------------------------------------------------------------
        // Always-on: instruction limit spinbox
        // -----------------------------------------------------------------------
        QLabel *limitLabel = new QLabel(
            tr("Max instructions (0 = unlimited):"), this);

        m_limitSpin = new QSpinBox(this);
        m_limitSpin->setRange(0, 2000000000);
        m_limitSpin->setValue(0);
        m_limitSpin->setMinimumWidth(220);
        m_limitSpin->setSpecialValueText(tr("0 (unlimited)"));

        // -----------------------------------------------------------------------
        // Optional: occurrence condition (enabled by checkbox)
        //
        // Checkbox label is just "Trace until" — the N spinbox and suffix label
        // sit on the same row so it reads as one sentence:
        //   [x] Trace until [ 1 ] th occurrence of:
        // -----------------------------------------------------------------------
        m_chkOccurrence = new QCheckBox(tr("Trace until"), this);

        m_occurrenceN = new QSpinBox(this);
        m_occurrenceN->setRange(1, 2000000000);
        m_occurrenceN->setValue(1);
        m_occurrenceN->setFixedWidth(70);
        m_occurrenceN->setEnabled(false);

        m_labelOccSuffix = new QLabel(tr("th occurrence of:"), this);
        m_labelOccSuffix->setEnabled(false);

        // Sub-options: PC vs mnemonic (indented below the checkbox row)
        m_radioPC = new QRadioButton(tr("PC value:"), this);
        m_radioPC->setChecked(true);
        m_radioPC->setEnabled(false);

        m_pcEdit = new QLineEdit(this);
        m_pcEdit->setPlaceholderText(tr("e.g. 4002B8A2"));
        m_pcEdit->setFixedWidth(140);
        m_pcEdit->setEnabled(false);

        m_radioMnemonic = new QRadioButton(tr("Instruction beginning:"), this);
        m_radioMnemonic->setEnabled(false);

        m_mnemonicEdit = new QLineEdit(this);
        m_mnemonicEdit->setPlaceholderText(tr("e.g. MOV"));
        m_mnemonicEdit->setFixedWidth(140);
        m_mnemonicEdit->setEnabled(false);

        // Explicit button group keeps the two sub-radios exclusive with each
        // other without interfering with any other widgets in the dialog.
        m_subGroup = new QButtonGroup(this);
        m_subGroup->addButton(m_radioPC,       0);
        m_subGroup->addButton(m_radioMnemonic, 1);

        // -----------------------------------------------------------------------
        // Behaviour flags
        // -----------------------------------------------------------------------
        m_chkPause    = new QCheckBox(
            tr("Pause emulation when end condition is reached"), this);
        m_chkDumpRegs = new QCheckBox(
            tr("Dump register values at every instruction"), this);
        m_chkLoopCompression = new QCheckBox(
            tr("Enable loop compression (suppress repeated PCs, MAME-compatible)"), this);
        m_chkLoopCompression->setChecked(true);
        m_chkPcOnly = new QCheckBox(
            tr("PC-only mode (omit disassembly \xe2\x80\x94 write bare program counter per line)"), this);

        QDialogButtonBox *buttons = new QDialogButtonBox(
            QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
            Qt::Horizontal, this);

        // -----------------------------------------------------------------------
        // Layout
        // -----------------------------------------------------------------------
        QVBoxLayout *root = new QVBoxLayout(this);
        root->setSpacing(8);
        root->setContentsMargins(12, 12, 12, 12);

        // Limit row (always active)
        root->addWidget(limitLabel);
        {
            QHBoxLayout *row = new QHBoxLayout();
            row->addSpacing(4);
            row->addWidget(m_limitSpin);
            row->addStretch();
            root->addLayout(row);
        }

        root->addSpacing(6);

        // "[x] Trace until  [ N ]  th occurrence of:"  — all on one row
        {
            QHBoxLayout *row = new QHBoxLayout();
            row->setSpacing(6);
            row->addWidget(m_chkOccurrence);
            row->addWidget(m_occurrenceN);
            row->addWidget(m_labelOccSuffix);
            row->addStretch();
            root->addLayout(row);
        }

        // "    ( ) PC value: [ edit ]"
        {
            QHBoxLayout *row = new QHBoxLayout();
            row->addSpacing(24);
            row->addWidget(m_radioPC);
            row->addWidget(m_pcEdit);
            row->addStretch();
            root->addLayout(row);
        }

        // "    ( ) Instruction beginning: [ edit ]"
        {
            QHBoxLayout *row = new QHBoxLayout();
            row->addSpacing(24);
            row->addWidget(m_radioMnemonic);
            row->addWidget(m_mnemonicEdit);
            row->addStretch();
            root->addLayout(row);
        }

        root->addSpacing(8);
        root->addWidget(m_chkPause);
        root->addWidget(m_chkDumpRegs);
        root->addWidget(m_chkLoopCompression);
        root->addWidget(m_chkPcOnly);
        root->addSpacing(4);
        root->addWidget(buttons);

        // -----------------------------------------------------------------------
        // Signal / slot connections
        // -----------------------------------------------------------------------
        connect(m_chkOccurrence, SIGNAL(toggled(bool)),
                this,            SLOT(onOccurrenceToggled(bool)));
        connect(m_radioPC,       SIGNAL(toggled(bool)),
                this,            SLOT(onSubModeChanged()));
        connect(m_radioMnemonic, SIGNAL(toggled(bool)),
                this,            SLOT(onSubModeChanged()));
        connect(buttons, SIGNAL(accepted()), this, SLOT(onAccept()));
        connect(buttons, SIGNAL(rejected()), this, SLOT(reject()));
    }

    EmulatorCore::TraceConfig config() const { return m_cfg; }

private slots:
    void onOccurrenceToggled(bool checked)
    {
        m_occurrenceN->setEnabled(checked);
        m_labelOccSuffix->setEnabled(checked);
        m_radioPC->setEnabled(checked);
        m_radioMnemonic->setEnabled(checked);
        m_pcEdit->setEnabled(checked && m_radioPC->isChecked());
        m_mnemonicEdit->setEnabled(checked && m_radioMnemonic->isChecked());
    }

    void onSubModeChanged()
    {
        bool occ = m_chkOccurrence->isChecked();
        m_pcEdit->setEnabled(occ && m_radioPC->isChecked());
        m_mnemonicEdit->setEnabled(occ && m_radioMnemonic->isChecked());
    }

    void onAccept()
    {
        m_cfg = EmulatorCore::TraceConfig();

        // Hard cap — always applied (0 = disabled/unlimited).
        m_cfg.maxInsns = static_cast<uint64_t>(m_limitSpin->value());

        // Occurrence condition — only if the checkbox is ticked.
        if (m_chkOccurrence->isChecked()) {
            uint32_t n = static_cast<uint32_t>(m_occurrenceN->value());
            if (m_radioPC->isChecked()) {
                QString pcStr = m_pcEdit->text().trimmed();
                if (pcStr.isEmpty()) {
                    QMessageBox::warning(this, tr("Input Required"),
                        tr("Please enter a PC value, or uncheck \"Trace until\"."));
                    return;
                }
                bool ok = false;
                uint32_t pc = pcStr.toUInt(&ok, 16);
                if (!ok) {
                    QMessageBox::warning(this, tr("Invalid PC"),
                        tr("PC value must be a hexadecimal number (e.g. 4002B8A2)."));
                    return;
                }
                m_cfg.useEndPC   = true;
                m_cfg.endPC      = pc;
                m_cfg.endPCCount = n;
            } else {
                QString prefix = m_mnemonicEdit->text().trimmed();
                if (prefix.isEmpty()) {
                    QMessageBox::warning(this, tr("Input Required"),
                        tr("Please enter an instruction prefix (e.g. MOV), or uncheck \"Trace until\"."));
                    return;
                }
                m_cfg.useEndMnemonic   = true;
                m_cfg.endMnemonic      = prefix;
                m_cfg.endMnemonicCount = n;
            }
        }

        m_cfg.pauseOnEnd      = m_chkPause->isChecked();
        m_cfg.dumpRegs        = m_chkDumpRegs->isChecked();
        m_cfg.loopCompression = m_chkLoopCompression->isChecked();
        m_cfg.pcOnly          = m_chkPcOnly->isChecked();

        accept();
    }

private:
    QSpinBox     *m_limitSpin;

    QCheckBox    *m_chkOccurrence;
    QSpinBox     *m_occurrenceN;
    QLabel       *m_labelOccSuffix;
    QButtonGroup *m_subGroup;
    QRadioButton *m_radioPC;
    QLineEdit    *m_pcEdit;
    QRadioButton *m_radioMnemonic;
    QLineEdit    *m_mnemonicEdit;

    QCheckBox    *m_chkPause;
    QCheckBox    *m_chkDumpRegs;
    QCheckBox    *m_chkLoopCompression;
    QCheckBox    *m_chkPcOnly;

    EmulatorCore::TraceConfig m_cfg;
};

// ---------------------------------------------------------------------------
// onTraceToggle() — start or stop instruction tracing.
// ---------------------------------------------------------------------------
void MainWindow::onTraceToggle()
{
    if (m_emuCore->isTracing()) {
        // --- Stop ---
        EmulatorCore::State before = pauseForRomLoad(m_emuCore, m_emuThread);
        m_emuCore->stopTrace();
        resumeAfterRomLoad(m_emuCore, before);

        m_traceAction->setText(tr("Start &Trace..."));
        m_traceAction->setChecked(false);
        return;
    }

    // --- Start: file path first ---
    QString path = QFileDialog::getSaveFileName(
        this,
        tr("Save Trace File"),
        QString("leappcx_trace.txt"),
        tr("Text Files (*.txt);;All Files (*)")
    );
    if (path.isEmpty()) {
        m_traceAction->setChecked(false);
        return;
    }

    // --- Settings dialog ---
    TraceSettingsDialog dlg(this);
    if (dlg.exec() != QDialog::Accepted) {
        m_traceAction->setChecked(false);
        return;
    }

    EmulatorCore::TraceConfig cfg = dlg.config();

    EmulatorCore::State before = pauseForRomLoad(m_emuCore, m_emuThread);
    bool started = m_emuCore->startTrace(path, cfg);
    resumeAfterRomLoad(m_emuCore, before);

    if (started) {
        m_traceAction->setText(tr("Stop &Trace"));
        m_traceAction->setChecked(true);
    } else {
        m_traceAction->setChecked(false);
    }
}

// ---------------------------------------------------------------------------
// onTraceAutoStopped() — the tracer closed itself after hitting its
// instruction limit.  The console messages were already emitted by
// EmulatorCore::onTraceLimitReached(); here we just reset the action state
// so the next click will start a fresh trace rather than try to stop one
// that is already closed.
// ---------------------------------------------------------------------------
void MainWindow::onTraceAutoStopped()
{
    m_traceAction->setText(tr("Start &Trace..."));
    m_traceAction->setChecked(false);
}

// ===========================================================================
// RegDumpSettingsDialog — lets the user pick which registers are printed
// before each traced instruction.
// ===========================================================================

// ---------------------------------------------------------------------------
// Descriptor for one register entry shown in the dialog.
// ---------------------------------------------------------------------------
struct RegEntry {
    const char *label;   // human-readable name shown next to the checkbox
    size_t      offset;  // offsetof(ArcRegs, field)
};

// Macro reused here (same definition as in Tracer.cpp via ArcRegs/offsetof).
#define RD_OFF(field) (offsetof(ArcRegs, field))

static const RegEntry kAllRegs[] = {
    // --- General-purpose r0–r25 ---
    { "r0",          RD_OFF(regs[0])  },
    { "r1",          RD_OFF(regs[1])  },
    { "r2",          RD_OFF(regs[2])  },
    { "r3",          RD_OFF(regs[3])  },
    { "r4",          RD_OFF(regs[4])  },
    { "r5",          RD_OFF(regs[5])  },
    { "r6",          RD_OFF(regs[6])  },
    { "r7",          RD_OFF(regs[7])  },
    { "r8",          RD_OFF(regs[8])  },
    { "r9",          RD_OFF(regs[9])  },
    { "r10",         RD_OFF(regs[10]) },
    { "r11",         RD_OFF(regs[11]) },
    { "r12",         RD_OFF(regs[12]) },
    { "r13",         RD_OFF(regs[13]) },
    { "r14",         RD_OFF(regs[14]) },
    { "r15",         RD_OFF(regs[15]) },
    { "r16",         RD_OFF(regs[16]) },
    { "r17",         RD_OFF(regs[17]) },
    { "r18",         RD_OFF(regs[18]) },
    { "r19",         RD_OFF(regs[19]) },
    { "r20",         RD_OFF(regs[20]) },
    { "r21",         RD_OFF(regs[21]) },
    { "r22",         RD_OFF(regs[22]) },
    { "r23",         RD_OFF(regs[23]) },
    { "r24",         RD_OFF(regs[24]) },
    { "r25",         RD_OFF(regs[25]) },
    // --- Named special registers ---
    { "r26 (GP)",    RD_OFF(regs[REG_GP])       },
    { "r27 (FP)",    RD_OFF(regs[REG_FP])       },
    { "r28 (SP)",    RD_OFF(regs[REG_SP])       },
    { "r29 (ILINK1)",RD_OFF(regs[REG_ILINK1])   },
    { "r30 (ILINK2)",RD_OFF(regs[REG_ILINK2])   },
    { "r31 (BLINK)", RD_OFF(regs[REG_BLINK])    },
    { "r57 (MLO)",   RD_OFF(regs[REG_MLO])      },
    { "r58 (MMID)",  RD_OFF(regs[REG_MMID])     },
    { "r59 (MHI)",   RD_OFF(regs[REG_MHI])      },
    { "r60 (LP_COUNT)", RD_OFF(regs[REG_LP_COUNT]) },
    { "r63 (PCL)",   RD_OFF(regs[REG_PCL])      },
    // --- Architecture state ---
    { "pc",          RD_OFF(pc)           },
    { "status32",    RD_OFF(status32)     },
    { "status32_l1", RD_OFF(status32_l1)  },
    { "status32_l2", RD_OFF(status32_l2)  },
    { "lp_start",    RD_OFF(lp_start)     },
    { "lp_end",      RD_OFF(lp_end)       },
    { "intvectorbase", RD_OFF(intvectorbase) },
    { "aux_irq_lev", RD_OFF(aux_irq_lev)  },
    { "aux_irq_lv12",RD_OFF(aux_irq_lv12) },
};
static const int kAllRegsCount = static_cast<int>(sizeof(kAllRegs) / sizeof(kAllRegs[0]));

#undef RD_OFF

class RegDumpSettingsDialog : public QDialog
{
    Q_OBJECT
public:
    explicit RegDumpSettingsDialog(QWidget *parent = 0)
        : QDialog(parent)
    {
        setWindowTitle(tr("Trace RegDump Settings"));
        setMinimumWidth(340);

        // -----------------------------------------------------------------------
        // Build checkbox list from kAllRegs, pre-ticking whatever is currently
        // in Tracer::getRegsToDump().
        // -----------------------------------------------------------------------
        const std::vector<size_t> &current = Tracer::getRegsToDump();

        QVBoxLayout *root = new QVBoxLayout(this);
        root->setSpacing(8);
        root->setContentsMargins(12, 12, 12, 12);

        QLabel *header = new QLabel(
            tr("Select registers to be dumped in the trace:"), this);
        root->addWidget(header);

        // Scrollable area so it stays compact even with many checkboxes.
        QScrollArea *scroll = new QScrollArea(this);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::StyledPanel);

        QWidget *inner = new QWidget(scroll);
        QVBoxLayout *cbLayout = new QVBoxLayout(inner);
        cbLayout->setSpacing(3);
        cbLayout->setContentsMargins(6, 6, 6, 6);

        for (int i = 0; i < kAllRegsCount; ++i) {
            QCheckBox *cb = new QCheckBox(tr(kAllRegs[i].label), inner);

            // Tick if this offset is in the current dump list.
            bool checked = false;
            for (size_t j = 0; j < current.size(); ++j) {
                if (current[j] == kAllRegs[i].offset) {
                    checked = true;
                    break;
                }
            }
            cb->setChecked(checked);
            cbLayout->addWidget(cb);
            m_checkboxes.append(cb);
        }

        cbLayout->addStretch();
        inner->setLayout(cbLayout);
        scroll->setWidget(inner);
        root->addWidget(scroll);

        QDialogButtonBox *buttons = new QDialogButtonBox(
            QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
            Qt::Horizontal, this);
        root->addWidget(buttons);

        connect(buttons, SIGNAL(accepted()), this, SLOT(onAccept()));
        connect(buttons, SIGNAL(rejected()), this, SLOT(reject()));
    }

private slots:
    void onAccept()
    {
        std::vector<size_t> offsets;
        for (int i = 0; i < m_checkboxes.size(); ++i) {
            if (m_checkboxes[i]->isChecked())
                offsets.push_back(kAllRegs[i].offset);
        }
        Tracer::setRegsToDump(offsets);
        accept();
    }

private:
    QList<QCheckBox *> m_checkboxes;
};

// ---------------------------------------------------------------------------
// onTraceRegDumpSettings() — Options → Trace RegDump Settings...
// ---------------------------------------------------------------------------
void MainWindow::onTraceRegDumpSettings()
{
    RegDumpSettingsDialog dlg(this);
    if (dlg.exec() == QDialog::Accepted)
        saveSettings(); // persist the new selection immediately
}

#include "MainWindow.moc"