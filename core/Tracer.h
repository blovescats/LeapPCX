#ifndef TRACER_H
#define TRACER_H

// ---------------------------------------------------------------------------
// Tracer - instruction-level execution trace writer
//
// Produces a text file whose format matches the MAME -debuglog trace so that
// LeapPCX and MAME traces can be diff'd side-by-side to find divergence.
//
// Format (one line per instruction):
//   XXXXXXXX: MNEMONIC operands
// where XXXXXXXX is the hex PC (no "0x" prefix), matching MAME exactly.
//
// Loop compression (exact match of MAME debugcpu.cpp tracer::update()):
//   MAME keeps a ring buffer of the last TRACE_LOOPS (256) PCs executed.
//   Before writing each instruction it counts how many times the current PC
//   already appears in that buffer.  If count > 1 (PC seen >= twice in the
//   window) the instruction is suppressed and m_loops is incremented.
//   Once a PC appears whose count is <= 1, MAME emits:
//
//     \n   (loops for N instructions)\n\n
//
//   and then writes that instruction normally.  N = suppressed count (NOT
//   iteration count).  Note the 3 leading spaces before the parenthesis.
//
// End conditions (independent — both may be active simultaneously):
//
//   Hard limit   — setLimit(N): stop after N instructions have been stepped
//                  through by the CPU, regardless of how many were suppressed
//                  by loop compression.  Checked BEFORE recording each
//                  instruction.  A limit of 0 means disabled.  Acts as a
//                  safe-guard cap even when an occurrence condition is also
//                  set.  Because loop-suppressed instructions count toward N,
//                  a busy-wait loop cannot prevent the tracer from stopping.
//
//   Occurrence   — setEndPC(pc, N) or setEndMnemonic(prefix, N): stop after
//                  the Nth time the condition is satisfied.  Checked AFTER
//                  writing the instruction so the triggering line is always
//                  included in the log.
//
// Either, both, or neither condition may be set.  Whichever fires first stops
// the trace.  The stop callback receives a StopReason indicating which fired.
//
// Optional flags:
//   dumpRegs — hint for EmulatorCore to append register lines via writeRawLine().
//
// Usage:
//   m_tracer.setBus(&m_bus);
//   m_tracer.setLimit(500000);          // hard cap (0 = off)
//   m_tracer.setEndPC(0x4002B8A2, 3);  // occurrence condition (optional)
//   m_tracer.setStopCallback(&fn, ctx);
//   m_tracer.open("leappcx_trace.txt");
//   m_cpu.setTraceCallback(&Tracer::traceCallback, &m_tracer);
//   ...
//   m_tracer.close();
//
// Thread safety: open()/close() are UI-thread calls; traceCallback() runs on
// the emulation thread.  No mutex needed as long as open()/close() are only
// called while the emulator is paused.
// ---------------------------------------------------------------------------

#include "ArcDisasm.h"
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

class Bus;
class Cpu;

// ---------------------------------------------------------------------------
// StopReason — why the tracer terminated automatically.
// ---------------------------------------------------------------------------
enum StopReason {
    StopManual,        // user clicked "Stop Trace"
    StopLimit,         // hard instruction-count limit reached
    StopEndCondition   // Nth PC or mnemonic match reached
};

class Tracer
{
public:
    Tracer();
    ~Tracer();

    void setBus(Bus *bus) { m_bus = bus; }
    void setCpu(Cpu *cpu) { m_cpu = cpu; }

    bool open(const std::string &path);
    void close();

    bool isOpen() const { return m_file != 0; }

    // -----------------------------------------------------------------------
    // End-condition configuration — set BEFORE open().
    //
    // setLimit() and setEndPC()/setEndMnemonic() are INDEPENDENT — both may
    // be active simultaneously.  The limit is a hard cap checked before each
    // write; the occurrence condition is checked after writing the triggering
    // instruction so it is always included in the log.  Whichever fires first
    // ends the trace.
    // -----------------------------------------------------------------------

    // Hard instruction cap.  Counts all instructions stepped through by the
    // CPU, including loop-compressed ones.  0 = disabled.
    void setLimit(uint64_t maxInsns);

    // Occurrence condition — stop after the Nth execution of 'pc' (N >= 1).
    // Replaces any previous occurrence condition; does not affect the limit.
    void setEndPC(uint32_t pc, uint32_t n);

    // Occurrence condition — stop after the Nth instruction whose disassembly
    // starts with 'prefix' (ASCII, case-insensitive first-token match).
    // Replaces any previous occurrence condition; does not affect the limit.
    void setEndMnemonic(const std::string &prefix, uint32_t n);

    // Disable only the occurrence condition (limit unchanged).
    void clearOccurrenceCondition();

    // Disable all end conditions.
    void clearAllConditions();

    // -----------------------------------------------------------------------
    // Optional flags
    // -----------------------------------------------------------------------

    // Hint for EmulatorCore: if true, call writeRawLine() after each
    // instruction to append register dumps.  The Tracer itself ignores this.
    bool dumpRegs;

    // When true (default), suppress repeated PCs using the MAME ring-buffer
    // algorithm and emit "(loops for N instructions)" annotations.
    // When false, every instruction is written unconditionally regardless of
    // how many times the same PC appears in the history window.
    bool loopCompression;

    // When true, write only the bare program counter on each instruction line
    // (e.g. "400702C4") instead of the full "400702C4: J_S.D [blink]" format.
    // Register dump lines above each instruction are still written as normal
    // when dumpRegs is also true.  Disassembly is still performed internally
    // when an OccMnemonic end-condition is active so that prefix matching
    // continues to work, but the disassembly text is not written to the file.
    bool pcOnly;

    // -----------------------------------------------------------------------
    // Accessors
    // -----------------------------------------------------------------------

    // Lines actually written to the file (loop-suppressed instructions do not
    // count).  Used for the "Written lines: N" console message.
    uint64_t written() const { return m_written; }

    // Total instructions stepped through by the CPU since open(), including
    // those suppressed by loop compression.  This is what the hard limit is
    // checked against so that a busy-wait loop cannot prevent the tracer from
    // stopping.
    uint64_t seen() const { return m_seen; }

    // -----------------------------------------------------------------------
    // Stop callback — fired on the emulation thread.
    //   StopLimit:        fired BEFORE close() (m_written is still valid).
    //   StopEndCondition: fired AFTER writing the triggering line, then
    //                     close() is called from within recordInsn().
    // -----------------------------------------------------------------------
    typedef void (*StopCallbackFn)(void *ctx, uint64_t written, StopReason reason);
    void setStopCallback(StopCallbackFn fn, void *ctx)
    {
        m_stopFn  = fn;
        m_stopCtx = ctx;
    }

    // Write a raw line directly (used by EmulatorCore for register dumps).
    void writeRawLine(const std::string &line);

    // Called by Cpu::step() BEFORE executing each instruction.
    static void traceCallback(void *ctx, uint32_t pc);

    // Emit a "[interrupted at XXXXXXXX, IRQ N]" line, matching MAME's
    // -debuglog annotation for interrupt dispatch.  Flushes any pending
    // loop-compression annotation first so ordering in the file stays
    // correct relative to suppressed instructions.
    void onInterrupt(uint32_t pc, int vector);

    // Called by Cpu::check_interrupts() when an interrupt is dispatched.
    // Trampoline matching Cpu::IrqTraceFn — install via
    //   cpu.setIrqTraceCallback(&Tracer::irqTraceCallback, &myTracer);
    static void irqTraceCallback(void *ctx, uint32_t pc, int vector);

    // -----------------------------------------------------------------------
    // Register dump configuration — which ArcRegs fields are printed before
    // each traced instruction.  Each element is a byte offset into ArcRegs
    // (computed via offsetof).  Persisted to application settings; the default
    // set mirrors the compile-time regsToDump[] from the original Tracer.cpp.
    // These are global (not per-instance) because all trace sessions share a
    // single user preference.
    // -----------------------------------------------------------------------
    static void setRegsToDump(const std::vector<size_t> &offsets);
    static const std::vector<size_t> &getRegsToDump();

private:
    Bus      *m_bus;
    Cpu      *m_cpu;
    FILE     *m_file;
    uint64_t  m_written;   // instructions actually written to file (excludes loop-suppressed)
    uint64_t  m_seen;      // all instructions stepped through since open() — used for limit check

    // -----------------------------------------------------------------------
    // Hard limit (independent of occurrence condition)
    // -----------------------------------------------------------------------
    uint64_t m_limit;      // 0 = disabled

    // -----------------------------------------------------------------------
    // Occurrence condition (independent of limit)
    // -----------------------------------------------------------------------
    enum OccMode { OccNone, OccPC, OccMnemonic };
    OccMode     m_occMode;
    uint32_t    m_occPC;       // OccPC: target program counter
    std::string m_occMnemonic; // OccMnemonic: lower-cased prefix to match
    uint32_t    m_occN;        // target occurrence count (>= 1)
    uint32_t    m_occHits;     // occurrences matched so far

    // -----------------------------------------------------------------------
    // Stop callback
    // -----------------------------------------------------------------------
    StopCallbackFn m_stopFn;
    void          *m_stopCtx;

    // -----------------------------------------------------------------------
    // Loop compression state — mirrors MAME debugcpu.cpp tracer exactly.
    //
    // m_history : ring buffer of the last TRACE_LOOPS PCs executed.
    // m_nextdex : index where the NEXT pc will be stored (wraps mod TRACE_LOOPS).
    // m_loops   : count of suppressed instructions since loop was detected.
    //
    // TRACE_LOOPS = 256, matching the constant in MAME's debugcpu.h.
    // -----------------------------------------------------------------------
    static const int TRACE_LOOPS = 256;

    uint32_t m_history[TRACE_LOOPS];
    int      m_nextdex;
    int      m_loops;

    // Flush any pending loop annotation to the file.
    void flushLoop();

    // Per-instruction trace logic (called from traceCallback).
    // Returns true if the tracer auto-stopped after this instruction.
    bool recordInsn(uint32_t pc);

    // Write one raw instruction line to file (unconditionally).
    // Returns the disassembly string (needed for mnemonic matching).
    std::string writeLine(uint32_t pc);

    // True if the first token of 'disasm' starts with m_occMnemonic (case-insensitive).
    bool mnemonicMatches(const std::string &disasm) const;

    // ArcDisasm read callback.
    static uint16_t busRead16(uint32_t addr, void *ctx);
};

#endif // TRACER_H
