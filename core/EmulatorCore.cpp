#include "EmulatorCore.h"
#include "ArcDisasm.h"
#include "hw/Bus.h"
#include "resources/test_frame.h"
#include <QElapsedTimer>
#include <QThread>
#include <functional>
#include <cctype>
#include <algorithm>

// ===========================================================================
// Construction / destruction
// ===========================================================================

EmulatorCore::EmulatorCore(QObject *parent)
    : QObject(parent)
    , m_ram(0)
    , m_tracePauseOnEnd(false)
    , m_faultCount(0)
    , m_unmappedCount(0)
{
    m_state           .store(StateIdle);
    m_runRequested    .store(0);
    m_pauseRequested  .store(0);
    m_resumeRequested .store(0);
    m_stopRequested   .store(0);
    m_resetRequested  .store(0);
    m_resetToPaused   .store(0);
    m_shutdownRequested.store(0);
    m_stepRequested   .store(0);
    m_stepCount       .store(0);
    m_runForActive    .store(0);
    m_runForInsnsRun   = 0;
    m_runForPCHits     = 0;
    m_runForMnemonicHits = 0;

    // Touch input defaults: centre of display, stylus lifted.
    m_touchX   .store(79);
    m_touchY   .store(79);
    m_touchDown.store(0);

    // Button input default: nothing held.
    m_buttonMask.store(0);

    // Wire a minimal bus map so that loadTestFrame() — called at the very
    // start of run() before any BIOS is loaded — can write to VRAM and arm
    // the LCD registers.  wireSubsystems() replaces this map once a BIOS ROM
    // is loaded and the full hardware layout is known.
    wireVramOnly();
}

EmulatorCore::~EmulatorCore()
{
    delete m_ram;
}

// ===========================================================================
// ROM loading — UI thread only, while IDLE or PAUSED.
// ===========================================================================

bool EmulatorCore::loadBiosRom(const QString &path)
{
    delete m_ram;
    m_ram = 0;

    if (!RomLoader::load(path, m_biosRomData, m_biosRomInfo)) {
        emit error(QString("Cannot open BIOS ROM: %1").arg(path));
        return false;
    }

    m_ram = new Ram(m_biosRomInfo.ramSize);
    wireSubsystems();
    return true;
}

bool EmulatorCore::loadCartRom(const QString &path)
{
    if (!CartLoader::load(path, m_cartRomData, m_cartInfo)) {
        emit error(QString("Cannot open cartridge ROM: %1").arg(path));
        return false;
    }

    wireSubsystems();
    return true;
}

void EmulatorCore::unloadCartRom()
{
    m_cartRomData.clear();
    m_cartInfo = CartInfo();
    wireSubsystems();
}

// ===========================================================================
// Control slots — set atomics and wake the appropriate condition.
// All safe to call from the UI thread at any time.
// ===========================================================================

// ---------------------------------------------------------------------------
// requestRun() — IDLE → RUNNING.
// Guarded: silently ignored if no BIOS is loaded or if not currently IDLE.
// The UI should also check hasCartRom() before enabling the Run button,
// but that policy lives in the UI layer, not here.
// ---------------------------------------------------------------------------
void EmulatorCore::requestRun()
{
    if (!hasBiosRom() || m_state.load() != StateIdle)
        return;

    m_runRequested.store(1);
    m_idleMutex.lock();
    m_idleCond.wakeAll();
    m_idleMutex.unlock();
}

// ---------------------------------------------------------------------------
// requestStop() — any active state → IDLE.
// Hardware is reset and the test frame reappears.  The thread keeps running.
// ---------------------------------------------------------------------------
void EmulatorCore::requestStop()
{
    m_stopRequested.store(1);
    wakeAllConditions();
}

// ---------------------------------------------------------------------------
// requestReset() — hard reset: stop the current session and immediately
// restart it without returning to the IDLE test-frame screen.
//
// The emulation thread services this by breaking out of the inner session
// loop, resetting hardware, and re-entering RUNNING — exactly as if the user
// had clicked Stop then Run, but without the IDLE flash.
//
// No-op if IDLE (nothing to reset) or if no BIOS is loaded.
// ---------------------------------------------------------------------------
void EmulatorCore::requestReset()
{
    int s = m_state.load();
    if (s == StateShutdown || !hasBiosRom())
        return;

    // Per spec:
    //   RUNNING  → RUNNING  (soft reset: restart session without going idle)
    //   PAUSED   → PAUSED   (reset hardware, stay paused so user can step/run from scratch)
    //   IDLE     → IDLE     (no-op: nothing running to reset)
    if (s == StateIdle)
        return;

    if (s == StatePaused) {
        // Reset hardware and re-enter PAUSED so the user can step/run from
        // the beginning without the emulator stopping entirely.
        m_resetToPaused.store(1);
        m_resetRequested.store(1);
    } else {
        // RUNNING or STEPPING: hot-reset, stay RUNNING.
        m_resetRequested.store(1);
    }
    wakeAllConditions();
}

// ---------------------------------------------------------------------------
// requestPause() — RUNNING → PAUSED.
// ---------------------------------------------------------------------------
void EmulatorCore::requestPause()
{
    m_pauseRequested.store(1);
    wakeAllConditions(); // kick out of the 16 ms frame-pacing sleep immediately
}

// ---------------------------------------------------------------------------
// requestResume() — PAUSED → RUNNING.
// ---------------------------------------------------------------------------
void EmulatorCore::requestResume()
{
    if (m_state.load() != StatePaused)
        return;

    m_resumeRequested.store(1);
    m_pauseMutex.lock();
    m_pauseCond.wakeAll();
    m_pauseMutex.unlock();
}

// ---------------------------------------------------------------------------
// requestStep(count) — execute `count` instructions then auto-pause.
// Safe from RUNNING (causes pause-after-N) or PAUSED (resumes for N).
// ---------------------------------------------------------------------------
void EmulatorCore::requestStep(int count)
{
    if (count < 1) count = 1;

    // Reject if idle or shutting down.
    int s = m_state.load();
    if (s == StateIdle || s == StateShutdown)
        return;

    m_stepCount.store(count);
    m_stepRequested.store(1);

    // Wake whichever condition the thread is sleeping on.
    wakeAllConditions();
}

// ---------------------------------------------------------------------------
// requestShutdown() — terminate the thread.
// ---------------------------------------------------------------------------
void EmulatorCore::requestShutdown()
{
    stopTrace(); // flush and close trace file before thread exits
    m_shutdownRequested.store(1);
    wakeAllConditions();
}

// ---------------------------------------------------------------------------
// setTouchState — update the touch input seen by the ADC tick.
//
// Called from the GUI thread (via DirectConnection) whenever the user
// presses, drags, or releases the stylus over the LCD widget.
//
// lx, ly : Leapster pixel coordinates, each 0–159.
// down   : non-zero while the stylus/mouse button is held.
//
// Writes three QAtomicInt values that the emulator thread reads once per
// frame (in the leapster_adc_frame_tick path) — safe without a mutex.
// ---------------------------------------------------------------------------
void EmulatorCore::setTouchState(int lx, int ly, int down)
{
    m_touchX   .store(lx);
    m_touchY   .store(ly);
    m_touchDown.store(down);
}

// ---------------------------------------------------------------------------
// setButtonState — update the GIODataIn button bits seen by gio_read().
//
// Called from the GUI thread once per frame (MainWindow polls its held-keys
// set on a ~60 Hz timer and converts it to this bit layout via
// leapsterButtonBit()). Stored atomically; consumed by the emulation thread
// once per emulated frame, same as setTouchState() above.
// ---------------------------------------------------------------------------
void EmulatorCore::setButtonState(unsigned int mask)
{
    m_buttonMask.store(static_cast<int>(mask));
}

// ---------------------------------------------------------------------------
// startTrace() — open a trace file and install the callback on the CPU.
// Call while PAUSED or IDLE only.
// ---------------------------------------------------------------------------
bool EmulatorCore::startTrace(const QString &path, const TraceConfig &cfg)
{
    stopTrace(); // close any existing trace first

    m_tracer.setBus(&m_bus);
    m_tracer.setCpu(&m_cpu);
    m_tracer.dumpRegs        = cfg.dumpRegs;
    m_tracer.loopCompression = cfg.loopCompression;
    m_tracer.pcOnly          = cfg.pcOnly;
    m_tracePauseOnEnd = cfg.pauseOnEnd;

    // Clear any leftover conditions from a previous session.
    m_tracer.clearAllConditions();

    // Hard instruction cap — always applied, independent of occurrence.
    m_tracer.setLimit(cfg.maxInsns);

    // Occurrence condition — independent of limit; both may fire.
    if (cfg.useEndPC) {
        m_tracer.setEndPC(cfg.endPC, cfg.endPCCount);
    } else if (cfg.useEndMnemonic && !cfg.endMnemonic.isEmpty()) {
        m_tracer.setEndMnemonic(cfg.endMnemonic.toStdString(), cfg.endMnemonicCount);
    }

    // Wire the unified stop callback.
    m_tracer.setStopCallback(&EmulatorCore::onTraceAutoStop, this);

    if (!m_tracer.open(path.toStdString())) {
        emit error(QString("[Trace] Cannot open file: %1").arg(path));
        return false;
    }

    m_cpu.setTraceCallback(&Tracer::traceCallback, &m_tracer);
    m_cpu.setIrqTraceCallback(&Tracer::irqTraceCallback, &m_tracer);

    // Build a human-readable description of the active conditions.
    QStringList condParts;

    if (cfg.maxInsns > 0)
        condParts << QString("limit: %1 insns").arg(cfg.maxInsns);
    else
        condParts << QString("no instruction limit");

    if (cfg.useEndPC) {
        condParts << QString("stop at %1th hit of PC 0x%2")
                        .arg(cfg.endPCCount)
                        .arg(cfg.endPC, 8, 16, QChar('0')).toUpper();
    } else if (cfg.useEndMnemonic && !cfg.endMnemonic.isEmpty()) {
        condParts << QString("stop at %1th \"%2\"")
                        .arg(cfg.endMnemonicCount)
                        .arg(cfg.endMnemonic);
    }

    QStringList flags;
    if (cfg.pauseOnEnd)       flags << "pause on end";
    if (cfg.dumpRegs)         flags << "reg dump";
    if (!cfg.loopCompression) flags << "loop compression OFF";
    if (cfg.pcOnly)           flags << "PC-only mode";
    if (!flags.isEmpty())
        condParts << QString("[%1]").arg(flags.join(", "));

    emit consoleMessage(
        QString("[Trace] Started \xe2\x86\x92 %1  (%2)").arg(path).arg(condParts.join("  |  ")));
    return true;
}

// ---------------------------------------------------------------------------
// onTraceAutoStop() — static Tracer::StopCallbackFn, fired on the emulation
// thread when any automatic end condition is hit.
// ---------------------------------------------------------------------------
void EmulatorCore::onTraceAutoStop(void *ctx, uint64_t written, StopReason reason)
{
    EmulatorCore *self = static_cast<EmulatorCore *>(ctx);

    // Unhook the CPU callback — Tracer::close() is about to be called (or has
    // just been called for EndPC/EndMnemonic where close() ran in recordInsn).
    // Setting the callback to null is safe to call redundantly.
    self->m_cpu.setTraceCallback(0, 0);
    self->m_cpu.setIrqTraceCallback(0, 0);

    // Emit the appropriate console message.
    switch (reason) {
        case StopLimit:
            emit self->consoleMessage(QString("[Trace] Trace reached instruction limit (%1 stepped, %2 written).")
                .arg(self->m_tracer.seen())
                .arg(written));
            break;
        case StopEndCondition:
            emit self->consoleMessage(QString("[Trace] Trace reached set end condition."));
            break;
        default:
            break;
    }
    // For StopLimit the line count was already included in the message above.
    if (reason != StopLimit)
        emit self->consoleMessage(QString("[Trace] Written lines: %1").arg(written));

    // Optionally pause the emulator.
    if (self->m_tracePauseOnEnd)
        self->requestPause();

    emit self->traceAutoStopped(QString()); // signal MainWindow to reset action
}

// ---------------------------------------------------------------------------
// stopTrace() — stop tracing manually and flush the file.
// ---------------------------------------------------------------------------
void EmulatorCore::stopTrace()
{
    if (!m_tracer.isOpen())
        return;

    m_cpu.setTraceCallback(0, 0);    // unhook first so no more callbacks fire
    m_cpu.setIrqTraceCallback(0, 0); // unhook first so no more callbacks fire
    uint64_t n = m_tracer.written();
    m_tracer.close();

    emit consoleMessage(QString("[Trace] Trace stopped manually."));
    emit consoleMessage(QString("[Trace] Written lines: %1").arg(n));
}

// ===========================================================================
// Run-for / run-until
// ===========================================================================

// ---------------------------------------------------------------------------
// startRunFor() — arm a run-for condition.
//
// Call from the UI thread while PAUSED or IDLE (callers are responsible for
// ensuring the emulator is not in RUNNING state while writing the config).
// The condition is evaluated at the start of each instruction fetch inside
// the RUNNING loop; when it fires the emulator auto-pauses and emits
// runForComplete().
// ---------------------------------------------------------------------------
void EmulatorCore::startRunFor(const RunForConfig &cfg)
{
    m_runForCfg          = cfg;
    m_runForInsnsRun     = 0;
    m_runForPCHits       = 0;
    m_runForMnemonicHits = 0;

    // The memory condition lives on the Cpu side (it has to be checked
    // from inside READ*/WRITE*, not from the frame loop) — arm or clear it
    // to match cfg before arming m_runForActive so the emu thread never
    // observes a stale memory condition from a previous run-for.
    if (cfg.useEndMem) {
        m_cpu.setRunForMemCondition(cfg.endMemAddr, cfg.endMemOnRead, cfg.endMemOnWrite,
                                     cfg.endMemEnforceValue, cfg.endMemValue);
    } else {
        m_cpu.clearRunForMemCondition();
    }

    m_runForActive.store(1); // arm last so the emu thread sees a consistent cfg
}

void EmulatorCore::cancelRunFor()
{
    m_runForActive.store(0);
    m_cpu.clearRunForMemCondition();
}

// ---------------------------------------------------------------------------
// Watchpoint — single slot, version 1.
// ---------------------------------------------------------------------------

void EmulatorCore::setWatchpoint(uint32_t watchAddr, bool onRead, bool onWrite)
{
    m_cpu.setWatchpoint(watchAddr, onRead, onWrite,
                        &EmulatorCore::watchpointTrampoline, this);
}

void EmulatorCore::clearWatchpoint()
{
    m_cpu.clearWatchpoint();
}

// ---------------------------------------------------------------------------
// IRQ Handling Settings.
//
// The callback is only installed on the Cpu while it would actually do
// something (notify and/or pause armed) — mirroring the watchpoint's
// zero-cost-when-idle design. Safe to call at any time, running or not.
// ---------------------------------------------------------------------------
void EmulatorCore::setIrqWatchConfig(const IrqWatchConfig &cfg)
{
    m_irqWatchCfg = cfg;

    if (cfg.notifyConsole || cfg.pauseOnHit)
        m_cpu.setIrqWatchCallback(&EmulatorCore::irqWatchTrampoline, this);
    else
        m_cpu.setIrqWatchCallback(0, 0);
}

// ---------------------------------------------------------------------------
// runForBusRead16() — ArcDisasm::ReadFn adapter used by the mnemonic check.
// ---------------------------------------------------------------------------
uint16_t EmulatorCore::runForBusRead16(uint32_t addr, void *ctx)
{
    return static_cast<EmulatorCore *>(ctx)->m_bus.read16(addr & ~1u);
}

// run() — emulation thread entry point.
//
// Structure:
//   1. One-time startup: reset hardware, load test frame, enter IDLE.
//   2. Outer loop: IDLE wait → RUNNING/SHUTDOWN.
//   3. Inner loop: frame execution → checks for pause/step/stop/shutdown.
//   4. On stop: reset hardware, re-arm test frame, return to IDLE wait.
//   5. On shutdown: break outer loop, emit stopped + shutdown state, return.
// ===========================================================================

void EmulatorCore::run()
{
    // -----------------------------------------------------------------------
    // One-time startup: reset hardware and display the test frame.
    // This runs exactly once for the lifetime of the thread.
    // -----------------------------------------------------------------------
    resetHardware(); // resets CPU/RAM/PPU/Audio
    loadTestFrame(); // writes baked VRAM data, arms LCD regs
    transitionTo(StateIdle);

    // -----------------------------------------------------------------------
    // Outer loop — idles here between emulation sessions.
    // Exits only on requestShutdown().
    // -----------------------------------------------------------------------
    while (true)
    {
        // --- Idle wait: sleep until requestRun() or requestShutdown() ---
        m_idleMutex.lock();
        while (m_runRequested.load() == 0 && m_shutdownRequested.load() == 0)
        {
            // Push the test frame periodically so the display stays live
            // (e.g. if a future animated title screen is added).
            // 500 ms timeout keeps the thread responsive to shutdown.
            m_idleCond.wait(&m_idleMutex, 500);
            pushFrame();

            // Re-check stop in case requestStop() arrived while idle
            // (harmless no-op, but clears the flag so it doesn't linger).
            m_stopRequested.store(0);
        }
        m_idleMutex.unlock();

        // --- Check shutdown before doing anything else ---
        if (m_shutdownRequested.load() != 0)
            break;

        // Clear the run request flag now that we're acting on it.
        m_runRequested.store(0);

        // -----------------------------------------------------------------------
        // RUNNING / PAUSED / STEPPING inner session
        // -----------------------------------------------------------------------
        //
        // These are declared here (above session_start) so that the goto from
        // the reset path does not jump over initialised declarations, which is
        // ill-formed in C++11.
        //
        // Cycles-per-frame from the identified ROM; fall back to 96 MHz / 60
        // for unknown ROMs so the loop runs at a sensible rate regardless.
        int CYCLES_PER_FRAME =
            (m_biosRomInfo.cpuSpeed > 0)
                ? (m_biosRomInfo.cpuSpeed / 60)
                : (96000000 / 60);

        // Hard cap on instructions per frame.  Prevents runaway spinning if
        // step() ever returns 0 or 1 (e.g. early stub phase).
        int MAX_INSNS_PER_FRAME = CYCLES_PER_FRAME / 2;

        // Pointer to timer context for cycle accounting (free-running timers).
        TimerCtx *timerCtx = leapster_get_timer_ctx();

        // Pointer to ADC context for the 60 Hz touchscreen tick.
        AdcCtx *adcCtx = leapster_get_adc_ctx();

        // Pointer to the GIODataIn button context — updated once per frame,
        // same cadence as the ADC tick below.
        ButtonsCtx *buttonsCtx = leapster_get_buttons_ctx();

        // Frame counter for throttling registersChanged() while RUNNING.
        // We emit every 10 frames (~6 Hz) — fast enough to look live in the
        // register dock, cheap enough not to flood the UI thread.
        int frameCount = 0;

        // Error-diffusion accumulator for cycle-accurate pacing.
        // Positive = we ran fewer cycles than the ideal this frame (debt);
        // negative = we ran more than the ideal (credit).
        // Added into the next frame's target so long-run average converges
        // to exactly CYCLES_PER_FRAME per frame regardless of per-frame noise.
        int cycleDebt = 0;

        // session_start: jumped to by the reset path so that requestReset()
        // can restart the session without returning through the idle wait.
        // Recompute the frame constants in case cpuSpeed changes between
        // sessions (e.g. a different ROM was loaded while paused).
        session_start:
        CYCLES_PER_FRAME    = (m_biosRomInfo.cpuSpeed > 0)
                                  ? (m_biosRomInfo.cpuSpeed / 60)
                                  : (96000000 / 60);
        MAX_INSNS_PER_FRAME = CYCLES_PER_FRAME / 2;
        frameCount          = 0;
        cycleDebt           = 0;

        // Speed gauge — accumulate cycles over a 1-second wall-clock window,
        // then emit speedChanged(percent) and reset.
        // targetCpuHz is the denominator: identified ROM speed or 96 MHz.
        qint64  speedAccumCycles = 0;   // CPU cycles executed in current window
        QElapsedTimer speedTimer;
        speedTimer.start();
        const qint64 TARGET_CPU_HZ = (m_biosRomInfo.cpuSpeed > 0)
                                         ? static_cast<qint64>(m_biosRomInfo.cpuSpeed)
                                         : 96000000LL;

        // Frame-pacing uses microsecond timestamps so we sleep only the
        // *remainder* of the 16,667 µs budget after CPU/PPU work completes.
        // TARGET_FRAME_US = 1,000,000 µs / 60 fps = 16,667 µs.
        static const qint64 TARGET_FRAME_US = 1000000LL / 60;
        QElapsedTimer frameTimer;

        // Reset hardware fresh for this session.
        resetHardware();
        // Note: loadTestFrame() is intentionally NOT called here — the BIOS
        // will write real content to VRAM as soon as it boots.

        // If the reset was triggered from PAUSED (user pressed Reset while
        // paused), re-enter PAUSED so they can step/run from the beginning.
        // Otherwise start RUNNING as normal.
        if (m_resetToPaused.load() != 0) {
            m_resetToPaused.store(0);
            transitionTo(StatePaused);
        } else {
            transitionTo(StateRunning);
        }

        // -----------------------------------------------------------------------
        // Inner loop — one iteration per emulated frame.
        // -----------------------------------------------------------------------
        bool sessionRunning = true;
        bool resetNeeded    = false; // set by requestReset() to re-run without idling
        while (sessionRunning)
        {
            // --- Shutdown takes priority over everything ---
            if (m_shutdownRequested.load() != 0) {
                sessionRunning = false;
                break;
            }

            // --- Reset: restart session without returning to idle ---
            if (m_resetRequested.load() != 0) {
                m_resetRequested.store(0);
                m_pauseRequested.store(0);
                m_stepRequested .store(0);
                // m_resetToPaused is consumed at session_start; leave it as-is.
                resetNeeded    = true;
                sessionRunning = false;
                break;
            }

            // --- Stop: return to idle ---
            if (m_stopRequested.load() != 0) {
                m_stopRequested.store(0);
                sessionRunning = false;
                break;
            }

            // --- Step mode ---
            if (m_stepRequested.load() != 0)
            {
                m_stepRequested.store(0);
                // A pause request may have arrived alongside the step request
                // (e.g. rapid UI clicks).  Clear it here so the next normal
                // frame does not see a stale flag and immediately re-pause.
                m_pauseRequested.store(0);
                int remaining = m_stepCount.load();
                if (remaining < 1) remaining = 1;

                transitionTo(StateStepping);

                int executed = 0;
                while (remaining > 0
                       && m_stopRequested.load()   == 0
                       && m_shutdownRequested.load() == 0)
                {
                    int cycles = m_cpu.step();
                    ++executed;
                    --remaining;
                    // Consume (and discard) any IRQ Handling Settings pause
                    // flag here — stepping always lands in PAUSED below
                    // regardless, and leaving the flag set would wrongly
                    // fire an immediate pause on the very next RUNNING frame.
                    (void)m_cpu.takeIrqPauseFlag();
                    if (timerCtx) {
                        timerCtx->totalCpuCycles += static_cast<uint64_t>(cycles);
                        leapster_timer_tick(timerCtx);
                    }
                    (void)cycles; // audio tick handled per-frame, not per-step
                }

                emit stepComplete(executed);
                emit registersChanged(buildRegsMap());
                pushFrame();

                // After stepping, always land in PAUSED regardless of what
                // state we entered from.
                transitionTo(StatePaused);
                // Fall through into the pause-wait block below.
            }

            // --- Pause wait ---
            if (m_state.load() == StatePaused)
            {
                m_pauseMutex.lock();
                while (m_resumeRequested.load()   == 0
                       && m_stepRequested.load()    == 0
                       && m_stopRequested.load()    == 0
                       && m_resetRequested.load()   == 0
                       && m_shutdownRequested.load() == 0)
                {
                    // Push frames while paused so the display widget stays
                    // alive and the debugger can see updated register state.
                    m_pauseCond.wait(&m_pauseMutex, 16);
                    pushFrame();
                }
                m_pauseMutex.unlock();

                // Handle requests that woke us.
                if (m_shutdownRequested.load() != 0) { sessionRunning = false; break; }
                if (m_stopRequested.load()     != 0) { m_stopRequested.store(0); sessionRunning = false; break; }
                if (m_resetRequested.load()    != 0) {
                    m_resetRequested.store(0);
                    m_stepRequested .store(0);
                    resetNeeded    = true;
                    sessionRunning = false;
                    break;
                }
                if (m_stepRequested.load()     != 0) { continue; } // step block handles it next iteration
                if (m_resumeRequested.load()   != 0) {
                    m_resumeRequested.store(0);
                    transitionTo(StateRunning);
                }

                continue; // re-enter the top of the inner loop
            }

            // ---------------------------------------------------------------
            // Normal RUNNING frame
            // ---------------------------------------------------------------

            // Check for a pause request before burning through a frame.
            if (m_pauseRequested.load() != 0) {
                m_pauseRequested.store(0);
                transitionTo(StatePaused);
                continue;
            }

            // Snapshot the time at the very start of this frame's work so
            // the pacing sleep below can subtract elapsed time precisely.
            frameTimer.start();

            // Error-diffusion cycle target for this frame.
            //
            // cycleDebt carries forward the signed difference between the
            // ideal cycle count and what we actually ran last frame.  Adding
            // it here means the long-run average converges to exactly
            // CYCLES_PER_FRAME per frame, compensating for both CPU stub
            // granularity and the overhead of the pacing code itself.
            //
            // Clamp to ±10 % of CYCLES_PER_FRAME so a single bad frame
            // (e.g. OS scheduling hiccup) cannot cause a runaway catch-up
            // burst that would make audio/video stutter.
            const int MAX_DEBT = CYCLES_PER_FRAME / 10;
            if (cycleDebt >  MAX_DEBT) cycleDebt =  MAX_DEBT;
            if (cycleDebt < -MAX_DEBT) cycleDebt = -MAX_DEBT;

            const int targetCycles = CYCLES_PER_FRAME + cycleDebt;

            // Execute one frame's worth of CPU cycles.
            int  cycles      = 0;
            int  insns       = 0;
            bool runForFired = false;
            bool irqPauseFired = false;
            while (cycles < targetCycles
                   && insns  < MAX_INSNS_PER_FRAME
                   && m_stopRequested.load()    == 0
                   && m_shutdownRequested.load() == 0
                   && m_pauseRequested.load()    == 0
                   && m_stepRequested.load()     == 0)
            {
                // -----------------------------------------------------------
                // Run-for / run-until condition check (BEFORE stepping).
                //
                // All checks happen before m_cpu.step() so that when the
                // condition fires, PC is already pointing at the matching
                // instruction — the CPU state the user will see is exactly
                // the instruction that triggered the stop.
                // -----------------------------------------------------------
                if (m_runForActive.load() != 0) {
                    bool condMet = false;

                    // Hard instruction cap.
                    if (!condMet && m_runForCfg.maxInsns > 0
                            && m_runForInsnsRun >= m_runForCfg.maxInsns) {
                        condMet = true;
                    }

                    // PC match condition.
                    if (!condMet && m_runForCfg.useEndPC) {
                        if (m_cpu.regs().pc == m_runForCfg.endPC) {
                            ++m_runForPCHits;
                            if (m_runForPCHits >= m_runForCfg.endPCCount)
                                condMet = true;
                        }
                    }

                    // Mnemonic prefix match condition (requires disassembly).
                    if (!condMet && m_runForCfg.useEndMnemonic) {
                        uint32_t pc = m_cpu.regs().pc;
                        std::string disasm =
                            ArcDisasm::disassemble(pc, &EmulatorCore::runForBusRead16, this);
                        // Extract the first whitespace-delimited token and
                        // compare it against the user-supplied prefix.
                        std::string tok;
                        for (size_t ci = 0; ci < disasm.size() && !isspace(disasm[ci]); ++ci)
                            tok += static_cast<char>(tolower(disasm[ci]));
                        std::string needle = m_runForCfg.endMnemonic.toLower().toStdString();
                        if (tok.size() >= needle.size()
                                && tok.compare(0, needle.size(), needle) == 0) {
                            ++m_runForMnemonicHits;
                            if (m_runForMnemonicHits >= m_runForCfg.endMnemonicCount)
                                condMet = true;
                        }
                    }

                    if (condMet) {
                        m_runForActive.store(0);
                        runForFired = true;
                        break; // exit inner step loop immediately; do NOT step
                    }

                    ++m_runForInsnsRun;
                }

                int n = m_cpu.step();
                cycles += n;
                ++insns;
                if (timerCtx) {
                    timerCtx->totalCpuCycles += static_cast<uint64_t>(n);
                    leapster_timer_tick(timerCtx);
                }

                // IRQ Handling Settings pause — Cpu::step() already skipped
                // executing the ISR's first instruction this call when this
                // fires, so PC is sitting exactly at the ISR's vector-table
                // entry. Stop the frame loop immediately, same as run-for.
                if (m_cpu.takeIrqPauseFlag()) {
                    irqPauseFired = true;
                    break;
                }

                // Run-For memory condition — Cpu latched this mid-instruction
                // (inside READ*/WRITE*), but we only act on it here, after
                // step() has returned, so the triggering instruction is
                // always allowed to fully retire first. PC is therefore
                // already sitting on the *next* instruction — right where
                // "start a trace from here" should pick up.
                if (m_cpu.takeRunForMemPauseFlag()) {
                    emit consoleMessage(
                        QString("[RunFor] Memory condition met — %1 address 0x%2 "
                                "(triggering instruction PC 0x%3); paused at PC 0x%4")
                            .arg(m_cpu.runForMemHitIsWrite() ? "write to" : "read from")
                            .arg(m_cpu.runForMemHitAddr(), 8, 16, QChar('0'))
                            .arg(m_cpu.runForMemHitPc(),   8, 16, QChar('0'))
                            .arg(m_cpu.regs().pc,          8, 16, QChar('0')));
                    m_runForActive.store(0);
                    m_cpu.clearRunForMemCondition();
                    runForFired = true;
                    break;
                }
            }

            // If the run-for condition fired, transition to paused right now
            // and skip all post-frame work (audio, pushFrame, pacing sleep)
            // so nothing disturbs the CPU state the user is about to inspect.
            if (runForFired) {
                transitionTo(StatePaused);
                emit runForComplete();
                continue; // back to top of session loop — already paused
            }

            // IRQ Handling Settings pause — same treatment as run-for: stop
            // immediately, skip all post-frame work, land in Paused. The
            // console notification (if enabled) was already emitted from
            // irqWatchTrampoline() at the moment the IRQ was dispatched.
            if (irqPauseFired) {
                transitionTo(StatePaused);
                continue; // back to top of session loop — already paused
            }

            // Carry the deficit/surplus into the next frame.
            cycleDebt = targetCycles - cycles;

            // Speed gauge: accumulate this frame's cycles into the 1-second
            // window.  When the window closes, compute and emit the percentage.
            speedAccumCycles += cycles;
            {
                qint64 elapsedMs = speedTimer.elapsed();
                if (elapsedMs >= 1000) {
                    // actual cycles/s over the window, scaled to percent of target
                    // Use elapsed ms (not a fixed 1000) for accuracy if the
                    // window ran slightly long due to scheduling jitter.
                    qint64 cyclesPerSec = (speedAccumCycles * 1000LL) / elapsedMs;
                    int pct = static_cast<int>((cyclesPerSec * 100LL) / TARGET_CPU_HZ);
                    emit speedChanged(pct);
                    speedAccumCycles = 0;
                    speedTimer.restart();
                }
            }

            // Tick audio for the cycles just executed.
            m_audio.step(cycles);

            // ADC / touchscreen tick — fires at 60 Hz (once per emulated frame).
            // Mirrors MAME's leapster_touch_adc_update timer.  We copy the
            // current touch state from the GUI-thread-written atomics into the
            // ADC context immediately before the tick so the FIFO always sees
            // the most recent stylus position.
            if (adcCtx) {
                // Map pixel coords (0–159) to ADC units (0x000–0x7F0).
                // Formula mirrors MAME's PORT_MINMAX(0x00, 0x7f0) lightgun scale.
                int px = m_touchX.load();
                int py = m_touchY.load();
                if (px < 0)   px = 0;
                if (px > 159) px = 159;
                if (py < 0)   py = 0;
                if (py > 159) py = 159;
                adcCtx->touch_x_adc = static_cast<uint32_t>(px * 0x7F0 / 159);
                adcCtx->touch_y_adc = static_cast<uint32_t>(py * 0x7F0 / 159);
                adcCtx->touch_down  = (m_touchDown.load() != 0);
                leapster_adc_frame_tick(adcCtx);
            }

            // Button tick — copy the GUI-thread-written mask into ButtonsCtx
            // so gio_read() sees this frame's held buttons. No "tick" function
            // is needed here (unlike ADC) since GIODataIn is purely
            // combinational — the mask just needs to be current when read.
            if (buttonsCtx) {
                buttonsCtx->mask = static_cast<uint32_t>(m_buttonMask.load());
            }

            // Render and push the frame.
            pushFrame();

            // Notify debugger widgets of updated CPU state, throttled to
            // ~6 Hz while running (every 10 frames) to keep UI thread load low.
            ++frameCount;
            if (frameCount >= 10) {
                frameCount = 0;
                emit registersChanged(buildRegsMap());
            }

            // Frame-pacing: busy-wait with a coarse msleep drain so we don't
            // spin at 100% CPU for the full 16.7 ms budget.
            //
            // Why not usleep()?  On Windows (including XP) QThread::usleep()
            // is implemented with Sleep(), which is clamped to the system
            // timer resolution (~15 ms on XP, ~1 ms on modern Windows with
            // timeBeginPeriod(1)).  Calling usleep(16167) often sleeps a full
            // 15 ms tick or overshoots the budget entirely, destroying pacing.
            //
            // Strategy:
            //   1. While more than 2 ms remain: sleep 1 ms at a time.
            //      Each msleep(1) undersleeps slightly (safe), and we re-check
            //      the timer after each tick so we never overshoot by more
            //      than one tick.
            //   2. Once inside the last 2 ms: yield-spin on the elapsed timer
            //      for sub-ms accuracy without burning a full core for long.
            //   Control flags are polled in both phases so stop/pause/shutdown
            //   are still responsive mid-sleep.
            {
                while (m_stopRequested.load()    == 0
                       && m_shutdownRequested.load() == 0
                       && m_pauseRequested.load()    == 0
                       && m_stepRequested.load()     == 0)
                {
                    qint64 elapsedUs = frameTimer.nsecsElapsed() / 1000;
                    qint64 remainUs  = TARGET_FRAME_US - elapsedUs;
                    if (remainUs <= 0)
                        break;
                    if (remainUs > 2000)
                        QThread::msleep(1);
                    else
                        QThread::yieldCurrentThread();
                }
            }
        }
        // --- End of inner session loop ---

        // If shutting down, break the outer loop immediately without resetting.
        if (m_shutdownRequested.load() != 0)
            break;

        // If a reset was requested, restart the session immediately without
        // returning to idle or showing the test frame.
        if (resetNeeded) {
            goto session_start;
        }

        // Normal stop: reset hardware and reload the test frame so the title
        // screen reappears cleanly while the user picks a new ROM.
        resetHardware();
        loadTestFrame();
        transitionTo(StateIdle);

    } // end outer loop

    // -----------------------------------------------------------------------
    // Shutdown path
    // -----------------------------------------------------------------------
    transitionTo(StateShutdown);
}

// ===========================================================================
// Internal helpers
// ===========================================================================

// ---------------------------------------------------------------------------
// transitionTo() — the only place m_state is written.
// Emits stateChanged() and the appropriate convenience alias signal.
// ---------------------------------------------------------------------------
void EmulatorCore::transitionTo(State s)
{
    State prev = static_cast<State>(m_state.load());
    m_state.store(static_cast<int>(s));
    emit stateChanged(s);

    // Emit convenience aliases so existing slot connections don't need
    // to be rewritten.
    switch (s) {
        case StateRunning:
            if (prev == StateIdle) {
                emit started();
                emit consoleMessage(tr("Emulator started.\n"));
            } else {
                emit resumed();
                emit consoleMessage(tr("Emulator resumed."));
            }
            break;
        case StatePaused:
            emit paused();
            if (prev != StateStepping)
                emit consoleMessage(tr("Emulator paused."));
            break;
        case StateStepping:
            // Do NOT emit paused() here — the UI is still in a "running"
            // context for the duration of the step.  paused() fires when
            // the step completes and we transition to StatePaused.
            break;
        case StateIdle:
            m_runForActive.store(0); // disarm any pending run-for on stop
            m_cpu.clearRunForMemCondition();
            emit stopped();
            emit consoleMessage(tr("Emulator stopped — ready."));
            break;
        case StateShutdown:
            m_runForActive.store(0);
            m_cpu.clearRunForMemCondition();
            emit stopped();
            emit consoleMessage(tr("Emulator shut down."));
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// wakeAllConditions() — wake all three CVs so the thread responds promptly
// to any control request regardless of which sleep it is currently in.
// ---------------------------------------------------------------------------
void EmulatorCore::wakeAllConditions()
{
    m_idleMutex.lock();   m_idleCond.wakeAll();   m_idleMutex.unlock();
    m_pauseMutex.lock();  m_pauseCond.wakeAll();   m_pauseMutex.unlock();
    m_sleepMutex.lock();  m_sleepCond.wakeAll();   m_sleepMutex.unlock();
}

// ---------------------------------------------------------------------------
// resetHardware() — bring all subsystems to power-on state.
// Called once at thread startup and once at the start of each new session.
// ---------------------------------------------------------------------------
void EmulatorCore::resetHardware()
{
    m_cpu.reset();
    if (m_ram) m_ram->reset();
    m_ppu.reset();
    m_audio.reset();
    leapster_reset_mmio(hasCartRom());
}

// ---------------------------------------------------------------------------
// loadTestFrame() — write the baked RGB444 title-screen image into VRAM via
// the bus and arm the LCD controller registers.
//
// This is called:
//   (a) Once at thread startup, to display the title screen immediately.
//   (b) After each requestStop(), so the title screen reappears cleanly.
//
// It is intentionally NOT called at the start of a normal emulation session
// (when requestRun() fires) — the BIOS owns VRAM from that point on.
//
// We write through m_bus.write8() rather than memcpy() into vramPtr()
// so that the same bus path the CPU uses is exercised.
// ---------------------------------------------------------------------------
void EmulatorCore::loadTestFrame()
{
    static const uint32_t VRAM_BASE = 0x03000000u;
    static const uint32_t DATA_SIZE =
        static_cast<uint32_t>(sizeof(TEST_FRAME_RGB444));

    for (uint32_t i = 0u; i < DATA_SIZE; ++i)
        m_bus.write8(VRAM_BASE + i, TEST_FRAME_RGB444[i]);

    m_ppu.lcdWrite(1, 0u);           // framebufferBase = 0
    m_ppu.lcdWrite(2, 240u);         // stride = 240 bytes/row (mode 4)
    m_ppu.lcdWrite(3, 0x80000004u);  // enable | mode 4 (RGB444)
}

// ---------------------------------------------------------------------------
// pushFrame() — render and emit one display frame.
// ---------------------------------------------------------------------------
void EmulatorCore::pushFrame()
{
    // Reset per-frame diagnostic rate limiters so a burst of errors on one
    // frame doesn't permanently suppress messages on subsequent frames.
    m_faultCount    = 0;
    m_unmappedCount = 0;

    const uint32_t *pixels = m_ppu.renderFrame();
    int byteCount = Ppu::W * Ppu::H * 4;
    emit frameReady(QByteArray(reinterpret_cast<const char*>(pixels), byteCount));
}

// ---------------------------------------------------------------------------
// wireVramOnly() — build a minimal pre-BIOS bus map.
//
// Delegates to build_vram_only_map() in Bus.cpp which has access to the
// internal LcdMmioCtx / lcd_read / lcd_write symbols.  Called from the
// constructor so loadTestFrame() in run() has a live write target before
// any BIOS ROM is loaded.  wireSubsystems() replaces this map in full
// once a BIOS ROM is loaded and the full hardware layout is known.
// ---------------------------------------------------------------------------
void EmulatorCore::wireVramOnly()
{
    std::vector<MemoryRegion> map = build_vram_only_map(&m_ppu);
    m_bus.setMap(map);
}

// ---------------------------------------------------------------------------
// wireSubsystems() — rebuild the bus memory map.
// Called after loadBiosRom() / loadCartRom() / unloadCartRom().
// ---------------------------------------------------------------------------
void EmulatorCore::wireSubsystems()
{
    uint8_t *ramPtr  = m_ram ? const_cast<uint8_t *>(m_ram->blob().data()) : 0;
    uint32_t ramSize = m_ram ? m_ram->size() : 0;

    const uint8_t *romPtr  = m_biosRomData.empty() ? 0 : m_biosRomData.data();
    uint32_t       romSize = static_cast<uint32_t>(m_biosRomData.size());

    const uint8_t *cartPtr  = m_cartRomData.empty() ? 0 : m_cartRomData.data();
    uint32_t       cartSize = static_cast<uint32_t>(m_cartRomData.size());

    std::vector<MemoryRegion> map;

    switch (m_biosRomInfo.consoleType) {
        case 1:
            map = build_leapster_2005_map(ramPtr, ramSize, romPtr, romSize,
                                          &m_audio, &m_ppu, cartPtr, cartSize);
            break;
        case 2:
            map = build_lmax_map(ramPtr, ramSize, romPtr, romSize,
                                 &m_audio, &m_ppu, cartPtr, cartSize);
            break;
        case 3:
            map = build_lstrtv_map(ramPtr, ramSize, romPtr, romSize,
                                   &m_audio, &m_ppu, cartPtr, cartSize);
            break;
        case 4:
            map = build_leapster2_map(ramPtr, ramSize, romPtr, romSize,
                                      &m_audio, &m_ppu, cartPtr, cartSize);
            break;
        case 0:
        default:
            map = build_leapster_2003_map(ramPtr, ramSize, romPtr, romSize,
                                          &m_audio, &m_ppu, cartPtr, cartSize);
            break;
    }

    m_bus.setMap(map);
    m_cpu.setBus(&m_bus);

    DmaMmioCtx *dmaCtx = leapster_get_dma_ctx();
    if (dmaCtx)
        dmaCtx->bus = &m_bus;

    // Wire Cpu* into every MMIO context that needs to assert IRQ lines.
    AdcCtx *adcCtx = leapster_get_adc_ctx();
    if (adcCtx)
        adcCtx->cpu = &m_cpu;

    AudioVoiceCtx *avCtx = leapster_get_audiovoice_ctx();
    if (avCtx)
        avCtx->cpu = &m_cpu;

    TimerCtx *timerCtx = leapster_get_timer_ctx();
    if (timerCtx) {
        timerCtx->cpu   = &m_cpu;
        timerCtx->cpuHz = (m_biosRomInfo.cpuSpeed > 0)
                              ? static_cast<uint32_t>(m_biosRomInfo.cpuSpeed)
                              : 96000000u;
    }

    // Wire PPU DMA completion IRQ (0x12) back to the CPU.
    // Without this the BIOS DMA completion handlers never fire.
    m_ppu.setIrqCallback(std::bind(&Cpu::assertIrq, &m_cpu, std::placeholders::_1));

    // Wire palette writes: AUX 0x1A in Cpu → Ppu::auxPaletteWrite
    m_cpu.setPaletteCallback(&EmulatorCore::paletteWriteTrampoline, this);

    // Wire UART TX output to our uartOutput() signal
    leapster_set_uart_callback(&EmulatorCore::uartTrampoline, this);

    // Wire CPU fault and Bus unmapped-access diagnostics
    installDiagnosticCallbacks();
}

// ---------------------------------------------------------------------------
// installDiagnosticCallbacks — wire CPU fault + Bus unmapped callbacks.
// Called at the end of wireSubsystems() so callbacks are always current
// after any map rebuild.
// ---------------------------------------------------------------------------
void EmulatorCore::installDiagnosticCallbacks()
{
    m_cpu.setFaultCallback(&EmulatorCore::cpuFaultTrampoline, this);
    m_cpu.setStackLogCallback(&EmulatorCore::stackLogTrampoline, this);
    m_bus.setUnmappedCallback(&EmulatorCore::busUnmappedTrampoline, this);
}

// ---------------------------------------------------------------------------
// buildRegsMap() — snapshot the CPU register file into a QMap suitable for
// passing to RegisterWidget::onRegistersChanged().
//
// The name strings must match the entries in RegisterWidget::k_regNames[].
// Call only from the emulation thread (reads m_cpu.regs() without locking —
// safe because the emulation thread is the only writer).
// ---------------------------------------------------------------------------
QMap<QString, quint32> EmulatorCore::buildRegsMap() const
{
    const ArcRegs &r = m_cpu.regs();
    QMap<QString, quint32> m;

    // r0–r25: general purpose (use "rN" keys matching RegisterWidget::k_regNames)
    for (int i = 0; i <= 25; ++i)
        m[QString("r%1").arg(i)] = r.regs[static_cast<size_t>(i)];

    // r26–r27: stored as "r26" / "r27" in RegisterWidget (not "gp"/"fp")
    m["r26"] = r.regs[26];
    m["r27"] = r.regs[27];

    // r28–r31: named aliases matching RegisterWidget::k_regNames[]
    m["sp"]     = r.regs[28];
    m["ilink1"] = r.regs[29];
    m["ilink2"] = r.regs[30];
    m["blink"]  = r.regs[31];

    // Special-purpose / aux-mapped registers
    m["pc"]       = r.pc;
    m["status32"] = r.status32;
    m["lp_count"] = r.regs[REG_LP_COUNT]; // r60
    m["lp_start"] = r.lp_start;
    m["lp_end"]   = r.lp_end;

    return m;
}