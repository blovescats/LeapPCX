#ifndef EMULATORPANEL_H
#define EMULATORPANEL_H

#include <QWidget>
#include "../core/EmulatorCore.h"

class DisplayWidget;
class QPushButton;

// ---------------------------------------------------------------------------
// EmulatorPanel
//
// The MainWindow central widget.  Stacks two rows vertically:
//
//   ┌─────────────────────────────────────────────┐
//   │              DisplayWidget                  │  ← expands to fill space
//   ├─────────────────────────────────────────────┤
//   │  [Run] [Pause/Resume] [Stop]  · [Step] [Reset] │  ← fixed-height bar
//   └─────────────────────────────────────────────┘
//
// Button enable/disable rules (enforced by updateButtonStates()):
//
//   Run          — IDLE && hasBios
//   Pause/Resume — RUNNING (shows "Pause") or PAUSED (shows "Resume")
//   Stop         — RUNNING || PAUSED || STEPPING
//   Step         — PAUSED
//   Reset        — RUNNING || PAUSED || STEPPING || (IDLE && hasBios)
//
// The Pause button is a toggle: its label swaps between "Pause" and "Resume"
// and it emits pauseClicked or resumeClicked accordingly.
//
// MainWindow connects:
//   - EmulatorCore::stateChanged  → this->onStateChanged()
//   - this::runClicked            → EmulatorCore::requestRun()
//   - this::pauseClicked          → EmulatorCore::requestPause()
//   - this::resumeClicked         → EmulatorCore::requestResume()
//   - this::stopClicked           → EmulatorCore::requestStop()
//   - this::stepClicked           → EmulatorCore::requestStep()
//   - this::resetClicked          → EmulatorCore::requestStop()
//   - EmulatorCore::frameReady    → displayWidget()->onFrameReady()
// ---------------------------------------------------------------------------
class EmulatorPanel : public QWidget
{
    Q_OBJECT

public:
    explicit EmulatorPanel(QWidget *parent = 0);

    // Access the inner display canvas so MainWindow can connect frameReady.
    DisplayWidget *displayWidget() const { return m_display; }

    // Call once after construction to set initial button state, and again
    // whenever hasBiosRom() or hasCartRom() changes (ROM load/unload).
    void updateButtonStates(EmulatorCore::State state,
                            bool hasBios,
                            bool hasCart);

signals:
    void runClicked();
    void pauseClicked();
    void resumeClicked();
    void stopClicked();
    void stepClicked();
    void resetClicked();

public slots:
    // Wired to EmulatorCore::stateChanged() by MainWindow.
    // Caches bios/cart flags so MainWindow only needs to call
    // updateButtonStates() when ROM presence actually changes.
    void onStateChanged(EmulatorCore::State newState);

private slots:
    // Intercepts m_pauseBtn::clicked() and dispatches to pauseClicked() or
    // resumeClicked() based on the cached state.
    void onPauseResumeClicked();

private:
    void buildUi();

    DisplayWidget *m_display;

    QPushButton *m_runBtn;
    QPushButton *m_pauseBtn;   // label toggles "Pause" ↔ "Resume"
    QPushButton *m_stopBtn;
    QPushButton *m_stepBtn;
    QPushButton *m_resetBtn;

    // Cached state, updated by updateButtonStates().
    EmulatorCore::State m_cachedState;
    bool                m_hasBios;
    bool                m_hasCart;
};

#endif // EMULATORPANEL_H
