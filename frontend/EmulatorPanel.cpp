#include "EmulatorPanel.h"
#include "DisplayWidget.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPushButton>
#include <QSpacerItem>

// ===========================================================================
// Construction
// ===========================================================================

EmulatorPanel::EmulatorPanel(QWidget *parent)
    : QWidget(parent)
    , m_display(0)
    , m_runBtn(0)
    , m_pauseBtn(0)
    , m_stopBtn(0)
    , m_stepBtn(0)
    , m_resetBtn(0)
    , m_cachedState(EmulatorCore::StateIdle)
    , m_hasBios(false)
    , m_hasCart(false)
{
    buildUi();

    // All buttons start disabled — caller must invoke updateButtonStates()
    // once ROM state is known (typically right after construction in
    // MainWindow::setupUi()).
    updateButtonStates(EmulatorCore::StateIdle, false, false);
}

// ===========================================================================
// buildUi
// ===========================================================================

void EmulatorPanel::buildUi()
{
    // --- Display canvas ---
    m_display = new DisplayWidget(this);

    // --- Control buttons ---
    m_runBtn   = new QPushButton(tr("Run"),   this);
    m_pauseBtn = new QPushButton(tr("Pause"), this);  // label swaps to "Resume"
    m_stopBtn  = new QPushButton(tr("Stop"),  this);
    m_stepBtn  = new QPushButton(tr("Step"),  this);
    m_resetBtn = new QPushButton(tr("Reset"), this);

    // Uniform size so the bar stays balanced when the label swaps.
    const int BTN_W = 72;   // wide enough for "Resume"
    const int BTN_H = 24;
    m_runBtn  ->setFixedSize(BTN_W, BTN_H);
    m_pauseBtn->setFixedSize(BTN_W, BTN_H);
    m_stopBtn ->setFixedSize(BTN_W, BTN_H);
    m_stepBtn ->setFixedSize(BTN_W, BTN_H);
    m_resetBtn->setFixedSize(BTN_W, BTN_H);

    // --- Control bar layout ---
    //   [Run][Pause/Resume][Stop]  <spacer>  [Step][Reset]
    QHBoxLayout *bar = new QHBoxLayout();
    bar->setContentsMargins(6, 3, 6, 3);
    bar->setSpacing(4);

    bar->addWidget(m_runBtn);
    bar->addWidget(m_pauseBtn);
    bar->addWidget(m_stopBtn);
    bar->addItem(new QSpacerItem(0, 0, QSizePolicy::Expanding, QSizePolicy::Minimum));
    bar->addWidget(m_stepBtn);
    bar->addWidget(m_resetBtn);

    // --- Outer layout: display expands, bar stays fixed ---
    QVBoxLayout *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    root->addWidget(m_display, /*stretch=*/1);
    root->addLayout(bar,       /*stretch=*/0);

    setLayout(root);

    // --- Signal forwarding ---
    // Pause/Resume are handled by the intercepting private slot so it can
    // dispatch the correct signal based on current state.
    connect(m_runBtn,   SIGNAL(clicked()), this, SIGNAL(runClicked()));
    connect(m_pauseBtn, SIGNAL(clicked()), this, SLOT(onPauseResumeClicked()));
    connect(m_stopBtn,  SIGNAL(clicked()), this, SIGNAL(stopClicked()));
    connect(m_stepBtn,  SIGNAL(clicked()), this, SIGNAL(stepClicked()));
    connect(m_resetBtn, SIGNAL(clicked()), this, SIGNAL(resetClicked()));
}

// ===========================================================================
// updateButtonStates
//
// Single authoritative place for enable/disable rules and the Pause/Resume
// label swap.  Call whenever state or ROM presence changes.
//
//  Run          IDLE && hasBios   (cart optional — BIOS-only boot permitted)
//  Pause/Resume RUNNING (shows "Pause")  ||  PAUSED (shows "Resume")
//  Stop         RUNNING || PAUSED || STEPPING
//  Step         PAUSED
//  Reset        RUNNING || PAUSED || STEPPING || (IDLE && hasBios)
// ===========================================================================

void EmulatorPanel::updateButtonStates(EmulatorCore::State state,
                                        bool hasBios,
                                        bool hasCart)
{
    Q_UNUSED(hasCart)  // reserved for future policy (e.g. require cart for Run)

    m_cachedState = state;
    m_hasBios     = hasBios;
    m_hasCart     = hasCart;

    const bool idle     = (state == EmulatorCore::StateIdle);
    const bool running  = (state == EmulatorCore::StateRunning);
    const bool paused   = (state == EmulatorCore::StatePaused);
    const bool stepping = (state == EmulatorCore::StateStepping);
    const bool active   = running || paused || stepping;

    m_runBtn->setEnabled(idle && hasBios);

    // Pause ↔ Resume toggle: show whichever action is available.
    if (paused) {
        m_pauseBtn->setText(tr("Resume"));
        m_pauseBtn->setEnabled(true);
    } else {
        m_pauseBtn->setText(tr("Pause"));
        m_pauseBtn->setEnabled(running);
    }

    m_stopBtn ->setEnabled(active);
    m_stepBtn ->setEnabled(paused);
    m_resetBtn->setEnabled(active || (idle && hasBios));
}

// ===========================================================================
// onPauseResumeClicked  (private slot)
//
// m_pauseBtn::clicked() routes here so we can inspect the cached state and
// emit the correct signal without the button needing to know about the core.
// ===========================================================================

void EmulatorPanel::onPauseResumeClicked()
{
    if (m_cachedState == EmulatorCore::StatePaused)
        emit resumeClicked();
    else
        emit pauseClicked();
}

// ===========================================================================
// onStateChanged  (public slot)
//
// Wired to EmulatorCore::stateChanged() by MainWindow.  Uses cached
// m_hasBios / m_hasCart so MainWindow only needs to call the full
// updateButtonStates() overload when ROM presence actually changes.
// ===========================================================================

void EmulatorPanel::onStateChanged(EmulatorCore::State newState)
{
    updateButtonStates(newState, m_hasBios, m_hasCart);
}
