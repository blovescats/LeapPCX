#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QThread>
#include <QDockWidget>
#include <QSet>
#include <QTimer>
#include <vector>

#include "../core/EmulatorCore.h"
#include "../core/hw/RomLoader.h"
#include "../core/hw/CartLoader.h"
#include "../core/hw/Bus.h" // LeapsterButton, ButtonCount
#include "BusDebugger.h"
#include "ConsoleWidget.h"
#include "RegisterWidget.h"
#include "DebuggerWidget.h"
#include "EmulatorPanel.h"

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = 0);
    ~MainWindow();

    // -----------------------------------------------------------------------
    // Control mapping — controlMap()[button] holds every Qt::Key code that
    // activates that LeapsterButton (see Bus.h). More than one key may map
    // to the same button (e.g. both W and Up Arrow trigger ButtonUp).
    //
    // Backed by s_controlMap, a static file-scope variable in MainWindow.cpp
    // (same pattern as Tracer::s_regsToDump / Tracer::getRegsToDump()).
    // Hardcoded to defaults on first run (seedDefaultControlMap() in
    // MainWindow.cpp); after that it round-trips through the registry via
    // QSettings ("Controls" group) in saveSettings()/loadSettings().
    //
    // A future Options -> Control Mapping... dialog would read and rewrite
    // this vector directly, the same way Options -> Trace RegDump
    // Settings... rewrites Tracer's list.
    // -----------------------------------------------------------------------
    static std::vector<std::vector<int> > &controlMap();

protected:
    void closeEvent(QCloseEvent *event) Q_DECL_OVERRIDE;
    void keyPressEvent(QKeyEvent *event)   Q_DECL_OVERRIDE;
    void keyReleaseEvent(QKeyEvent *event) Q_DECL_OVERRIDE;

private slots:
    // -----------------------------------------------------------------------
    // EmulatorCore state — single slot drives all UI updates.
    // Connected to m_emuCore->stateChanged(EmulatorCore::State).
    // -----------------------------------------------------------------------
    void onEmulatorStateChanged(EmulatorCore::State newState);

    // Error message from the core — appended to the console.
    void onEmulatorError(const QString &message);
    void onCpuFault(const QString &message, bool isIllegal);

    // Emulation speed gauge — percent of target CPU Hz actually achieved.
    // Only meaningful while StateRunning; ignored in other states.
    void onSpeedChanged(int percent);

    // -----------------------------------------------------------------------
    // Menu actions
    // -----------------------------------------------------------------------
    void onLoadBiosRom();
    void onLoadCartRom();

    // -----------------------------------------------------------------------
    // Trace control
    // -----------------------------------------------------------------------
    void onTraceToggle();      // Start or stop tracing (toolbar button)
    void onTraceAutoStopped(); // Fired when tracer hits its instruction limit
    void onTraceRegDumpSettings(); // Options → Trace RegDump Settings...

    // Run For / Until...
    void onRunFor();           // Debug → Run For / Until...
    void onRunForComplete();   // Fired when the run-for condition is met

    // Watchpoint
    void onWatchpointAction(); // Debug → Add Watchpoint... / Delete Watchpoint...

    // IRQ Handling Settings
    void onIrqHandlingSettings(); // Debug → IRQ Handling Settings...

    // Bus dump
    void onDumpBusPortion();   // Debug → Dump System Bus Portion...

    // Polls m_heldKeys against controlMap() once per frame (~60 Hz) and
    // pushes the resulting GIODataIn bitmask to the emulator core.
    void onControlPollTick();

private:
    // -----------------------------------------------------------------------
    // Setup / teardown
    // -----------------------------------------------------------------------
    void setupUi();
    void setupDocks();

    // Start the emulator thread at construction.  The thread runs for the
    // entire application lifetime; it idles between sessions.
    void startEmulatorThread();

    // Signal the core to shut down and block until the thread exits.
    // Called from closeEvent() and ~MainWindow().
    void stopEmulatorThread();

    void saveSettings();
    void loadSettings();

    // -----------------------------------------------------------------------
    // Emulator
    // -----------------------------------------------------------------------
    QThread      *m_emuThread;
    EmulatorCore *m_emuCore;

    // -----------------------------------------------------------------------
    // Debug adapter
    // -----------------------------------------------------------------------
    BusDebugger *m_busDebugger;

    // -----------------------------------------------------------------------
    // Docks
    // -----------------------------------------------------------------------
    QDockWidget *m_dockDebugger;
    QDockWidget *m_dockConsole;
    QDockWidget *m_dockRegisters;

    // Dock inner widgets
    DebuggerWidget *m_debuggerWidget;
    ConsoleWidget  *m_consoleWidget;
    RegisterWidget *m_registerWidget;

    // Central display + control panel
    EmulatorPanel  *m_emuPanel;

    // Trace toolbar action (checkable — checked = tracing active)
    QAction *m_traceAction;

    // Run-for menu action (non-checkable; disabled while condition is armed)
    QAction *m_runForAction;

    // Watchpoint menu action (label toggles between Add / Delete)
    QAction *m_watchpointAction;

    // Bus dump menu action
    QAction *m_dumpBusAction;

    // -----------------------------------------------------------------------
    // Keyboard control input
    // -----------------------------------------------------------------------

    // Qt::Key codes currently held down, updated by keyPressEvent()/
    // keyReleaseEvent(). Polled (not pushed) so the emulator always sees a
    // consistent snapshot once per frame — see onControlPollTick().
    QSet<int> m_heldKeys;

    // Fires at ~60 Hz (same cadence as DisplayWidget's repaint timer) and
    // drives onControlPollTick().
    QTimer *m_controlPollTimer;
};

#endif // MAINWINDOW_H