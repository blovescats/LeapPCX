#ifndef EMULATORCORE_H
#define EMULATORCORE_H

#include <QObject>
#include <QAtomicInt>
#include <QMutex>
#include <QWaitCondition>
#include <QByteArray>
#include <QMap>
#include <QString>

#include "hw/Cpu.h"
#include "hw/Ppu.h"
#include "hw/Audio.h"
#include "hw/Ram.h"
#include "hw/Bus.h"
#include "hw/RomLoader.h"
#include "hw/CartLoader.h"
#include "Tracer.h"

// ---------------------------------------------------------------------------
// EmulatorCore — orchestrator and emulation state machine.
//
// Owns all hardware subsystems.  Runs on a dedicated QThread that is started
// at application launch and lives until the application exits.  The thread
// is NEVER restarted — it idles between sessions rather than being destroyed.
//
// === State machine ===
//
//   IDLE
//     The thread is alive but no emulation is running.  The test-frame title
//     screen is displayed.  The thread sleeps in a QWaitCondition until
//     requestRun() (or requestShutdown()) wakes it.
//     Entry: app launch (after loadTestFrame()), or after requestStop() from
//            any active state.
//
//   RUNNING
//     Normal emulation: execute CYCLES_PER_FRAME CPU cycles, tick audio,
//     render a frame, sleep ~16 ms.  Transitions out via requestPause(),
//     requestStop(), requestStep(), or requestShutdown().
//     Entry: requestRun() while IDLE.
//
//   PAUSED
//     CPU loop suspended.  The thread sleeps on m_pauseCond.  The PPU still
//     renders and pushes frames so the display does not freeze.
//     Transitions out via requestResume(), requestStep(), requestStop(), or
//     requestShutdown().
//     Entry: requestPause() while RUNNING, or after a step completes.
//
//   STEPPING
//     Execute exactly m_stepCount instructions then auto-transition to PAUSED.
//     The count is set by requestStep(n).
//     Entry: requestStep() while RUNNING or PAUSED.
//
//   SHUTDOWN (terminal)
//     run() returns.  Only requestShutdown() triggers this.  requestStop()
//     does NOT exit the thread — it returns to IDLE so the test frame
//     reappears and the user can load a different ROM.
//
// === Thread-safety contract ===
//
//   All request*() slots are safe to call from the UI thread at any time.
//   They set atomics and/or wake a condition variable; they never block.
//
//   loadBiosRom() and loadCartRom() write vectors that the emulation loop
//   also reads.  Call these only while IDLE or PAUSED — the UI must enforce
//   this via button state (use isIdle() / isPaused() as guards).
//
// ---------------------------------------------------------------------------
class EmulatorCore : public QObject
{
    Q_OBJECT

public:
    // -----------------------------------------------------------------------
    // State enum — carried by stateChanged() so the UI can drive all button
    // enable/disable logic from a single connection.
    // -----------------------------------------------------------------------
    enum State {
        StateIdle     = 0, // thread alive, test frame showing, awaiting Run
        StateRunning  = 1, // emulation loop executing
        StatePaused   = 2, // loop suspended, display still updating
        StateStepping = 3, // executing N instructions then auto-pausing
        StateShutdown = 4  // terminal — thread about to exit
    };

    explicit EmulatorCore(QObject *parent = 0);
    ~EmulatorCore();

    // -----------------------------------------------------------------------
    // ROM loading — UI thread only, while IDLE or PAUSED.
    // -----------------------------------------------------------------------

    // Load the system BIOS ROM.  Allocates RAM and builds the memory map.
    // Returns false and emits error() on failure.
    bool loadBiosRom(const QString &path);

    // Load a cartridge ROM and rewire the bus to include the cart region.
    // Returns false and emits error() on failure.
    bool loadCartRom(const QString &path);

    // Remove the current cartridge from the bus.
    void unloadCartRom();

    // -----------------------------------------------------------------------
    // State predicates — safe to call from any thread.
    // -----------------------------------------------------------------------
    bool hasBiosRom() const { return !m_biosRomData.empty(); }
    bool hasCartRom() const { return !m_cartRomData.empty(); }
    bool isIdle()     const { return m_state.load() == StateIdle; }
    bool isRunning()  const { return m_state.load() == StateRunning; }
    bool isPaused()   const { return m_state.load() == StatePaused; }
    bool isStepping() const { return m_state.load() == StateStepping; }

    State state() const { return static_cast<State>(m_state.load()); }

    // -----------------------------------------------------------------------
    // ROM info accessors
    // -----------------------------------------------------------------------
    const RomInfo  &biosRomInfo() const { return m_biosRomInfo; }
    const CartInfo &cartRomInfo() const { return m_cartInfo; }

    const uint8_t *romData() const
        { return m_biosRomData.empty() ? 0 : m_biosRomData.data(); }
    uint32_t romSize() const
        { return static_cast<uint32_t>(m_biosRomData.size()); }

    // -----------------------------------------------------------------------
    // Debug accessors — use only while PAUSED or IDLE.
    // -----------------------------------------------------------------------
    Bus *bus() { return &m_bus; }
    const std::vector<MemoryRegion> &memoryMap() const { return m_bus.regions(); }
	
    // -----------------------------------------------------------------------
    // RunForConfig — configuration for a run-for/run-until condition.
    //
    // Unlike TraceConfig this carries no trace-specific flags (no file,
    // no register dump, no loop compression).  When all conditions are
    // satisfied the emulator auto-pauses and runForComplete() is emitted.
    // -----------------------------------------------------------------------
    struct RunForConfig {
        // Hard instruction cap — stop after executing this many instructions
        // since startRunFor() was called.  0 = disabled.
        uint64_t maxInsns;

        // Occurrence condition — stop at the Nth execution of endPC.
        bool     useEndPC;
        uint32_t endPC;
        uint32_t endPCCount;   // N (>= 1)

        // Occurrence condition — stop at the Nth instruction whose mnemonic
        // begins with endMnemonic (case-insensitive prefix match).
        bool     useEndMnemonic;
        QString  endMnemonic;
        uint32_t endMnemonicCount; // N (>= 1)

        // Memory condition — stop the first time endMemAddr is read and/or
        // written (independent single-slot condition on the Cpu side; see
        // Cpu::setRunForMemCondition()). No occurrence count — fires on the
        // first qualifying access, since the point is to catch state the
        // instant it appears rather than count past it.
        //
        // endMemEnforceValue only applies when endMemOnWrite is set: the
        // write only counts if the four bytes at endMemAddr equal
        // endMemValue afterward, packed in hex-editor display order (first
        // byte = most significant) — see Cpu::checkRunForMemHit().
        bool     useEndMem;
        uint32_t endMemAddr;
        bool     endMemOnRead;
        bool     endMemOnWrite;
        bool     endMemEnforceValue;
        uint32_t endMemValue;

        RunForConfig()
            : maxInsns(0)
            , useEndPC(false), endPC(0), endPCCount(1)
            , useEndMnemonic(false), endMnemonicCount(1)
            , useEndMem(false), endMemAddr(0)
            , endMemOnRead(false), endMemOnWrite(false)
            , endMemEnforceValue(false), endMemValue(0)
        {}
    };

    // Arm a run-for condition.  Safe to call from the UI thread while
    // PAUSED or IDLE; the condition is checked as soon as the loop is RUNNING.
    // Overwrites any previously armed condition.
    void startRunFor(const RunForConfig &cfg);

    // Disarm the current run-for condition without pausing.
    void cancelRunFor();

    bool isRunForArmed() const { return m_runForActive.load() != 0; }

    // -----------------------------------------------------------------------
    // Watchpoint — single slot, version 1.
    //
    // Call from the UI thread while the emulator is IDLE or PAUSED.
    // setWatchpoint() arms the watchpoint; clearWatchpoint() disarms it.
    // When armed, any CPU bus access (load, store, push, pop, DMA, etc.)
    // that touches watchAddr emits a consoleMessage() with the details.
    //
    // onRead / onWrite independently select which access types fire.
    // At least one must be true for the watchpoint to do anything.
    //
    // watchpointActive() is safe to call from any thread.
    // -----------------------------------------------------------------------
    void setWatchpoint(uint32_t watchAddr, bool onRead, bool onWrite);
    void clearWatchpoint();
    bool watchpointActive() const { return m_cpu.watchpointActive(); }

    // -----------------------------------------------------------------------
    // IRQ Handling Settings — Debug -> IRQ Handling Settings... dialog.
    //
    // Independent of, and orthogonal to, both the watchpoint above and the
    // trace's own IRQ annotation (Tracer::irqTraceCallback) — this fires
    // whether or not a trace is currently open.
    //
    // irqNumber == -1 matches every IRQ vector; otherwise only the given
    // vector number (decimal) matches. When a match occurs:
    //   - notifyConsole prints a "[IRQ Watch] ..." line via consoleMessage()
    //   - pauseOnHit pauses the emulator right at the ISR's vector-table
    //     entry, before its first instruction executes (see Cpu::step())
    //
    // Persists across sessions the same way the watchpoint and control
    // mapping do — set once via setIrqWatchConfig() (from loadSettings() at
    // startup, or from the dialog), and left alone otherwise.
    // -----------------------------------------------------------------------
    struct IrqWatchConfig {
        bool    notifyConsole;
        bool    pauseOnHit;
        int32_t irqNumber; // -1 = match any IRQ

        IrqWatchConfig() : notifyConsole(false), pauseOnHit(false), irqNumber(-1) {}
    };

    void setIrqWatchConfig(const IrqWatchConfig &cfg);
    const IrqWatchConfig &irqWatchConfig() const { return m_irqWatchCfg; }

	// Configuration passed to startTrace().
    struct TraceConfig {
        // Hard instruction cap — always checked first, before writing.
        // 0 = disabled (no limit).  Acts as a safe-guard even when an
        // occurrence condition is also set.
        uint64_t    maxInsns;

        // Occurrence condition — stop at the Nth matching instruction.
        // Independent of maxInsns; both may be active at the same time.
        bool        useEndPC;           // stop at Nth execution of endPC
        uint32_t    endPC;
        uint32_t    endPCCount;         // N (>= 1)
        bool        useEndMnemonic;     // stop at Nth mnemonic prefix match
        QString     endMnemonic;        // prefix string (case-insensitive)
        uint32_t    endMnemonicCount;   // N (>= 1)

        // Behaviour flags
        bool        pauseOnEnd;     // pause emulator when trace auto-stops
        bool        dumpRegs;       // append register snapshot after each insn
        bool        loopCompression;// suppress repeated PCs (MAME-compatible)
        bool        pcOnly;         // write bare PC only (no disassembly text)

        TraceConfig()
            : maxInsns(0)
            , useEndPC(false)
            , endPC(0)
            , endPCCount(1)
            , useEndMnemonic(false)
            , endMnemonicCount(1)
            , pauseOnEnd(false)
            , dumpRegs(false)
            , loopCompression(true)
            , pcOnly(false)
        {}
    };

signals:
    // -----------------------------------------------------------------------
    // Signals — all emitted on the emulation thread; connect to UI slots
    // with Qt::QueuedConnection (automatic when crossing thread boundaries).
    // -----------------------------------------------------------------------

    // Primary state signal.  Connect UI button enable/disable logic here.
    void stateChanged(EmulatorCore::State newState);

    // Convenience aliases (emitted alongside stateChanged).
    void started();  // IDLE  → RUNNING
    void stopped();  // any   → IDLE (also fires before SHUTDOWN)
    void paused();   // RUNNING/STEPPING → PAUSED
    void resumed();  // PAUSED → RUNNING

    // Per-frame display update (W * H * 4 bytes, ARGB8888).
    void frameReady(QByteArray argb8888);

    // Error message — display in the console widget or a status bar.
    void error(const QString &message);

    // Informational console log line — emitted by the core on every state
    // transition so the frontend does not need to duplicate the messages.
    void consoleMessage(const QString &message);

    // UART output — one complete line from the Leapster BIOS serial port.
    // Emitted on '\n', '\r', or when the internal accumulator reaches 256 chars.
    // QString is natively handled by Qt's queued connection machinery, so no
    // qRegisterMetaType call is needed.  Connect to ConsoleWidget::appendUartLine().
    void uartLine(const QString &line);

    // CPU fault — unknown or illegal opcode encountered.
    // message is a formatted string ready to display in the console.
    // isIllegal: true = architecturally illegal encoding; false = unimplemented
    // extension opcode.  Connect to ConsoleWidget::appendError() /
    // appendWarning() as appropriate.
    void cpuFault(const QString &message, bool isIllegal);

    // Bus unmapped access — read or write to an address with no mapped region.
    // Connect to ConsoleWidget::appendWarning().
    void busUnmapped(const QString &message);

    // Emitted when a step sequence finishes (instructionsExecuted may be
    // slightly more than requested if the CPU executes multi-cycle ops).
    void stepComplete(int instructionsExecuted);

    // Emitted when a run-for/run-until condition fires.  The emulator is
    // already requesting a pause when this signal is emitted.  Connect to a
    // MainWindow slot to update the status bar and clear the action state.
    void runForComplete();

    // Emitted when the tracer auto-closes after reaching its instruction limit.
    // message contains the path and instruction count for display in the console.
    void traceAutoStopped(const QString &message);

    // Emitted after each step (and after each frame when RUNNING) so the
    // RegisterWidget can display current CPU state.  The map uses the same
    // register-name strings RegisterWidget::onRegistersChanged() expects:
    // "r0"–"r31", "pc", "status32", "lp_count", "lp_start", "lp_end".
    void registersChanged(QMap<QString, quint32> regs);

    // Emitted roughly once per real-time second while RUNNING.
    // percent = (actual CPU cycles executed in the last second /
    //            target CPU Hz) * 100.
    // Target is m_biosRomInfo.cpuSpeed when identified, 96000000 otherwise.
    // Connect to a status-bar slot so the user can see emulation speed.
    void speedChanged(int percent);

public slots:
    // -----------------------------------------------------------------------
    // Control slots — all thread-safe and non-blocking.
    // -----------------------------------------------------------------------

    // Entry point: connect to QThread::started().  Do not call directly.
    void run();

    // IDLE → RUNNING.
    // No-op if not IDLE or if no BIOS ROM is loaded.
    // The UI Run button must guard this with hasBiosRom() (and ideally
    // hasCartRom() too, depending on policy).
    void requestRun();

    // RUNNING / PAUSED / STEPPING → IDLE.
    // Resets all hardware and re-displays the test frame.
    // Does NOT exit the thread (use requestShutdown() for that).
    void requestStop();

    // RUNNING → PAUSED.  No-op if already PAUSED or IDLE.
    void requestPause();

    // PAUSED → RUNNING.  No-op if not PAUSED.
    void requestResume();

    // Execute exactly `count` instructions, then transition to PAUSED.
    // Safe to call from RUNNING (causes an implicit pause-after-N) or
    // from PAUSED (resumes for N instructions then re-pauses).
    // Values < 1 are clamped to 1.
    void requestStep(int count);

    // No-arg overload — executes exactly 1 instruction.
    // Provided so Qt's old-style SLOT(requestStep()) string lookup resolves
    // correctly (default arguments are invisible to the MOC).
    void requestStep() { requestStep(1); }

    // Hard reset: stop the current session and immediately restart it.
    // Equivalent to Stop followed by Run, but atomic from the UI's perspective
    // — the emulator never returns to the IDLE test-frame screen.
    // No-op if IDLE (nothing running to reset) or if no BIOS is loaded.
    void requestReset();

    // RUNNING / PAUSED / IDLE → SHUTDOWN.
    // Exits the emulation thread.  Call from MainWindow::closeEvent()
    // or QApplication::aboutToQuit().
    void requestShutdown();

    // ---------------------------------------------------------------------------
    // Touch input — safe to call from the GUI thread at any time.
    //
    // lx, ly  : Leapster display pixel coordinates (0–159 each).
    // down    : non-zero while the stylus/mouse button is held.
    //
    // The values are stored atomically and consumed by leapster_adc_frame_tick()
    // once per emulated frame (~60 Hz), exactly as MAME's ADC timer fires.
    // ---------------------------------------------------------------------------
    void setTouchState(int lx, int ly, int down);

    // ---------------------------------------------------------------------------
    // Button input — safe to call from the GUI thread at any time.
    //
    // mask uses GIODataIn bit positions (see leapsterButtonBit() in Bus.h) —
    // one bit per currently-held Leapster button, regardless of which
    // keyboard key(s) triggered it. The frontend (MainWindow) polls its
    // held-keys set once per frame, converts it to this bit layout via
    // leapsterButtonBit(), and calls setButtonState().
    //
    // The value is stored atomically and copied into ButtonsCtx::mask once
    // per emulated frame (right alongside the ADC/touch tick), exactly like
    // setTouchState().
    // ---------------------------------------------------------------------------
    void setButtonState(unsigned int mask);

    // -----------------------------------------------------------------------
    // Trace control — call while PAUSED or IDLE only.
    // -----------------------------------------------------------------------

    

    // Start tracing to 'path' using 'cfg'.
    // Returns false if the file cannot be opened (check console for error).
    bool startTrace(const QString &path, const TraceConfig &cfg);

    // Stop tracing and flush/close the file.
    void stopTrace();

    bool isTracing() const { return m_tracer.isOpen(); }
    uint64_t traceWritten() const { return m_tracer.written(); }

private:
    // -----------------------------------------------------------------------
    // Hardware subsystems
    // -----------------------------------------------------------------------
    Bus    m_bus;
    Cpu    m_cpu;
    Ppu    m_ppu;
    Audio  m_audio;
    Ram   *m_ram;     // heap-allocated in loadBiosRom() once RAM size is known
    Tracer m_tracer;          // instruction trace writer (off by default)
    bool   m_tracePauseOnEnd; // pause emulator when trace auto-stops

    // -----------------------------------------------------------------------
    // ROM data
    // -----------------------------------------------------------------------
    std::vector<uint8_t> m_biosRomData;
    RomInfo              m_biosRomInfo = RomInfo();
    std::vector<uint8_t> m_cartRomData;
    CartInfo             m_cartInfo = CartInfo();

    // -----------------------------------------------------------------------
    // State machine atomics
    // -----------------------------------------------------------------------

    // Current state.  Written ONLY by the emulation thread inside run().
    // Read by any thread via the public predicates above.
    QAtomicInt m_state;            // holds State enum values

    // Request flags — set (1) by the UI thread, cleared (0) by the emulation
    // thread once the request has been serviced.
    QAtomicInt m_runRequested;       // requestRun()
    QAtomicInt m_pauseRequested;     // requestPause()
    QAtomicInt m_resumeRequested;    // requestResume()
    QAtomicInt m_stopRequested;      // requestStop()
    QAtomicInt m_resetRequested;     // requestReset()
	QAtomicInt m_resetToPaused;
    QAtomicInt m_shutdownRequested;  // requestShutdown()
    QAtomicInt m_stepRequested;      // requestStep()
    QAtomicInt m_stepCount;          // instruction count for step mode

    // Touch input (GUI thread writes, emulator thread reads each frame tick).
    // X and Y are stored in Leapster-pixel space (0–159); setTouchState()
    // converts to ADC units when writing into AdcCtx.
    QAtomicInt m_touchX;    // 0–159; default 79 (center)
    QAtomicInt m_touchY;    // 0–159; default 79 (center)
    QAtomicInt m_touchDown; // 0 = lifted, 1 = pressed

    // Button input (GUI thread writes via setButtonState(), emulator thread
    // reads each frame tick). Bit layout matches GIODataIn (see
    // leapsterButtonBit() in Bus.h) — stored verbatim, no translation needed
    // on the emulator-thread side.
    QAtomicInt m_buttonMask; // bit set = that GIO button bit is currently held

    // -----------------------------------------------------------------------
    // Condition variables
    // -----------------------------------------------------------------------

    // Idle wait — emulation thread sleeps here in StateIdle.
    QMutex         m_idleMutex;
    QWaitCondition m_idleCond;

    // Pause wait — emulation thread sleeps here in StatePaused.
    QMutex         m_pauseMutex;
    QWaitCondition m_pauseCond;

    // Frame-pacing sleep — woken early by any control request.
    QMutex         m_sleepMutex;
    QWaitCondition m_sleepCond;

    // -----------------------------------------------------------------------
    // Internal helpers (emulation thread only)
    // -----------------------------------------------------------------------
    void wireVramOnly();              // minimal pre-BIOS map: VRAM + LCD MMIO only
    void wireSubsystems();            // rebuild bus map after ROM load
    void resetHardware();             // reset all subsystems + test frame
    void loadTestFrame();             // write baked image to VRAM, arm LCD regs
    void pushFrame();                 // render PPU → emit frameReady()
    void transitionTo(State s);       // set m_state, emit stateChanged + aliases
    void wakeAllConditions();         // wake idle + pause + sleep CVs together
    QMap<QString, quint32> buildRegsMap() const; // snapshot CPU regs for RegisterWidget

    // Static Tracer::StopCallbackFn — fired on the emulation thread when any
    // automatic end condition is hit (limit, PC match, mnemonic match).
    // Emits traceAutoStopped so MainWindow can reset the trace action, and
    // optionally requests a pause if the TraceConfig had pauseOnEnd set.
    static void onTraceAutoStop(void *ctx, uint64_t written, StopReason reason);

    // Static trampolines for C-style callbacks (palette write, UART output)
    static void paletteWriteTrampoline(void *ctx, uint32_t data)
    {
        static_cast<EmulatorCore *>(ctx)->m_ppu.auxPaletteWrite(data);
    }
    static void uartTrampoline(void *ctx, char ch)
    {
        // Called on the emulation thread.  Accumulate chars into m_uartLine;
        // emit uartLine(QString) on newline or overflow so that exactly one
        // complete line crosses the thread boundary per signal.  QString is
        // a registered Qt meta-type and works reliably with queued connections
        // across threads — char is not, which is why we don't emit per-char.
        EmulatorCore *self = static_cast<EmulatorCore *>(ctx);
        if (ch == '\n' || ch == '\r') {
            if (!self->m_uartLine.isEmpty()) {
                emit self->uartLine(self->m_uartLine);
                self->m_uartLine.clear();
            }
        } else if (static_cast<unsigned char>(ch) >= 0x20
                   && static_cast<unsigned char>(ch) < 0x7F) {
            self->m_uartLine += QChar(ch);
            if (self->m_uartLine.length() >= 256) {
                emit self->uartLine(self->m_uartLine);
                self->m_uartLine.clear();
            }
        }
        // Control chars other than \n/\r are silently dropped.
    }

    // -----------------------------------------------------------------------
    // CPU fault trampoline — called on unknown/illegal opcodes.
    // Rate-limited: at most one unique message per FAULT_RATE_LIMIT calls to
    // avoid flooding the console during tight loops over bad code.
    // -----------------------------------------------------------------------
    static void cpuFaultTrampoline(void *ctx, uint32_t pc,
                                   uint32_t opword, bool isIllegal)
    {
        EmulatorCore *self = static_cast<EmulatorCore *>(ctx);
        if (self->m_faultCount < FAULT_RATE_LIMIT) {
            ++self->m_faultCount;
            // Format:  [CPU] Illegal opcode 0xXXXXXXXX at PC=0xXXXXXXXX
            //      or: [CPU] Unknown opcode  0xXXXXXXXX at PC=0xXXXXXXXX
            const char *tag = isIllegal ? "Illegal opcode" : "Unknown opcode";
            QString msg = QString("[CPU] %1 0x%2 at PC=0x%3")
                .arg(QString::fromLatin1(tag))
                .arg(opword, 8, 16, QChar('0'))
                .arg(pc,     8, 16, QChar('0'));
            emit self->cpuFault(msg, isIllegal);
        }
    }

    // -----------------------------------------------------------------------
    // Bus unmapped-access trampoline.
    // -----------------------------------------------------------------------
    static void busUnmappedTrampoline(void *ctx, uint32_t addr,
                                      bool isWrite, uint8_t val)
    {
        EmulatorCore *self = static_cast<EmulatorCore *>(ctx);
        if (self->m_unmappedCount < FAULT_RATE_LIMIT) {
            ++self->m_unmappedCount;
            uint32_t pc = self->m_cpu.regs().pc;
            QString msg = isWrite
                ? QString("[Bus] Unmapped write  addr=0x%1  val=0x%2  PC=0x%3")
                    .arg(addr, 8, 16, QChar('0'))
                    .arg(val,  2, 16, QChar('0'))
                    .arg(pc,   8, 16, QChar('0'))
                : QString("[Bus] Unmapped read   addr=0x%1  PC=0x%2")
                    .arg(addr, 8, 16, QChar('0'))
                    .arg(pc,   8, 16, QChar('0'));
            emit self->busUnmapped(msg);
        }
    }

    // -----------------------------------------------------------------------
    // Stack log trampoline — called after each PUSH_S / POP_S / ST.AW [sp] /
    // LD.AB [sp] instruction.
    //
    // Routing is controlled by Cpu::kStackLogToConsole and
    // Cpu::kStackLogToTracefile (compile-time flags in Cpu.h).
    //
    // Log format:
    //   [PUSH rN=0xVVVVVVVV to   0xAAAAAAAA, stack position 0xSSSSSSSS]
    //   [POP  rN=0xVVVVVVVV from 0xAAAAAAAA, stack position 0xSSSSSSSS]
    // -----------------------------------------------------------------------
    static void stackLogTrampoline(void *ctx, bool isPush,
                                   uint32_t value, uint32_t addr,
                                   uint32_t spAfter, const char *regName)
    {
        EmulatorCore *self = static_cast<EmulatorCore *>(ctx);
        const QString msg = QString("[%1 %2=0x%3 %4 0x%5, stack position 0x%6]")
            .arg(isPush ? "PUSH" : "POP ")
            .arg(QString::fromLatin1(regName))
            .arg(value,   8, 16, QChar('0'))
            .arg(isPush ? "to  " : "from")
            .arg(addr,    8, 16, QChar('0'))
            .arg(spAfter, 8, 16, QChar('0'));
        if (Cpu::kStackLogToConsole)
            emit self->consoleMessage(msg);
        if (Cpu::kStackLogToTracefile && self->m_tracer.isOpen())
            self->m_tracer.writeRawLine(msg.toStdString());
    }

    // Watchpoint hit — formats and emits a consoleMessage.
    static void watchpointTrampoline(void *ctx, bool isWrite,
                                     uint32_t accessAddr, uint32_t value,
                                     uint32_t pc)
    {
        EmulatorCore *self = static_cast<EmulatorCore *>(ctx);
        QString msg;
        if (isWrite)
            msg = QString("[Watchpoint] Written 0x%1 to address 0x%2, PC 0x%3")
                      .arg(value,      8, 16, QChar('0'))
                      .arg(accessAddr, 8, 16, QChar('0'))
                      .arg(pc,         8, 16, QChar('0'));
        else
            msg = QString("[Watchpoint] Read 0x%1 from address 0x%2, PC 0x%3")
                      .arg(value,      8, 16, QChar('0'))
                      .arg(accessAddr, 8, 16, QChar('0'))
                      .arg(pc,         8, 16, QChar('0'));
        emit self->consoleMessage(msg);
    }

    // IRQ watch hit — wired to Cpu::setIrqWatchCallback(). Fires from
    // check_interrupts() for every dispatched IRQ, independent of tracing.
    // Filters on m_irqWatchCfg.irqNumber, optionally logs to the console,
    // and returns whether Cpu should pause immediately after this dispatch
    // (see the m_irqPauseFired check in Cpu::step()).
    static bool irqWatchTrampoline(void *ctx, uint32_t pc, int vector)
    {
        EmulatorCore *self = static_cast<EmulatorCore *>(ctx);
        const IrqWatchConfig &cfg = self->m_irqWatchCfg;

        if (cfg.irqNumber >= 0 && cfg.irqNumber != vector)
            return false; // not the vector we're watching

        if (cfg.notifyConsole) {
            emit self->consoleMessage(
                QString("[IRQ Watch] IRQ %1 fired, interrupted at PC 0x%2%3")
                    .arg(vector)
                    .arg(pc, 8, 16, QChar('0'))
                    .arg(cfg.pauseOnHit ? QString(" \xe2\x80\x94 pausing.") : QString()));
        }

        return cfg.pauseOnHit;
    }

    // Current IRQ Handling Settings — see setIrqWatchConfig()/irqWatchConfig().
    IrqWatchConfig m_irqWatchCfg;

    // Run-for condition state — armed by startRunFor(), cleared when the
    // condition fires or cancelRunFor() is called.
    RunForConfig m_runForCfg;
    QAtomicInt   m_runForActive;      // 1 = condition armed
    uint64_t     m_runForInsnsRun;    // instructions executed since arm
    uint32_t     m_runForPCHits;      // times endPC matched
    uint32_t     m_runForMnemonicHits;// times mnemonic matched

    // Static bus-read helper for ArcDisasm inside the run-for check.
    static uint16_t runForBusRead16(uint32_t addr, void *ctx);

    // One message per FAULT_RATE_LIMIT events; counters reset each frame.
    static const int FAULT_RATE_LIMIT = 4;
    int m_faultCount;
    int m_unmappedCount;

    // Wire CPU fault + Bus unmapped callbacks after every map rebuild.
    void installDiagnosticCallbacks();

    // UART line accumulator — assembles chars into lines for ConsoleWidget
    QString m_uartLine;
};

// Register so stateChanged() can cross the thread boundary as a queued signal.
// Call qRegisterMetaType<EmulatorCore::State>() in main() before the thread
// is started.
Q_DECLARE_METATYPE(EmulatorCore::State)

#endif // EMULATORCORE_H