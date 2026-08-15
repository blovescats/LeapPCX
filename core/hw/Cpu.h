#ifndef CPU_H
#define CPU_H

#include <cstdint>

class Bus;

// ---------------------------------------------------------------------------
// ArcRegs — complete ARCTangent-A5 / ARCompact architectural state.
//
// Register file layout (matches toadster172 MAME arcompact.h):
//   regs[0x00–0x19]  r0–r25   general purpose
//   regs[0x1A]       r26      GP  (global pointer)
//   regs[0x1B]       r27      FP  (frame pointer)
//   regs[0x1C]       r28      SP  (stack pointer)
//   regs[0x1D]       r29      ILINK1 (level-1 IRQ return)
//   regs[0x1E]       r30      ILINK2 (level-2 IRQ return)
//   regs[0x1F]       r31      BLINK  (branch-and-link return)
//   regs[0x20–0x38]  r32–r56  reserved / architecture extensions
//   regs[0x39]       r57      MLO   (multiply result low 32 bits)
//   regs[0x3A]       r58      MMID  (multiply result mid — overlaps)
//   regs[0x3B]       r59      MHI   (multiply result high 32 bits)
//   regs[0x3C]       r60      LP_COUNT (hardware loop counter)
//   regs[0x3D]       r61      reserved
//   regs[0x3E]       r62      LIMM  pseudo-register (long immediate sink)
//   regs[0x3F]       r63      PCL   (PC aligned to 32-bit boundary, read-only)
//
// Separate state (not addressable as registers):
//   pc               full program counter (16-bit aligned, not 32)
//   status32         flags word:  bit11=Z  bit10=N  bit9=C  bit8=V
//                                 bit2=E2  bit1=E1  bit0=H(halt)
//   status32_l1/l2   STATUS32 shadow copies for nested IRQ levels
//   lp_start/lp_end  aux-register loop bounds (aux 0x02 / 0x03)
//   intvectorbase    interrupt vector table base (aux 0x25), 1 KB aligned
//   aux_irq_lev      level-2 IRQ bitmask (aux 0x200)
//   aux_irq_lv12     pending IRQ level flags (aux 0x043)
//   timer[2][3]      two timers: [n][0]=count [n][1]=ctrl [n][2]=limit
//   debug            debug register (bit23 = ZZ sleep flag)
//   pending_ints     bitmask of asserted IRQ lines
// ---------------------------------------------------------------------------
struct ArcRegs {
    uint32_t regs[64];        // full 64-entry register file

    uint32_t pc;              // actual PC (16-bit aligned)
    uint32_t status32;        // FLAGS: Z/N/C/V/E1/E2
    uint32_t status32_l1;     // STATUS32 shadow — IRQ level 1
    uint32_t status32_l2;     // STATUS32 shadow — IRQ level 2

    uint32_t lp_start;        // AUX 0x02 — hardware loop start
    uint32_t lp_end;          // AUX 0x03 — hardware loop end
    uint32_t intvectorbase;   // AUX 0x25 — interrupt vector base

    uint32_t aux_irq_lev;     // AUX 0x200 — which IRQs are level-2
    uint32_t aux_irq_lv12;    // AUX 0x043 — pending level 1/2 flags

    uint32_t timer[2][3];     // timers 0 and 1: [n][0]=count,[1]=ctrl,[2]=limit
    uint32_t debug;           // debug register (ZZ=bit23)

    uint32_t pending_ints;    // bitmask of asserted IRQ lines

    // Delay-slot state
    bool     delay_active;    // true while executing the delay-slot instruction
    bool     delay_link;      // true if the branch was a link (BL/JL)
    uint32_t delay_jump;      // target PC to jump to after the delay slot

    // Hardware loop guard
    bool     allow_loop_check; // suppressed for one cycle after branches/IRQ
};

// Convenience indices into ArcRegs::regs[]
enum ArcRegIndex {
    REG_GP     = 0x1A,  // r26
    REG_FP     = 0x1B,  // r27
    REG_SP     = 0x1C,  // r28
    REG_ILINK1 = 0x1D,  // r29
    REG_ILINK2 = 0x1E,  // r30
    REG_BLINK  = 0x1F,  // r31
    REG_MLO    = 0x39,  // r57 — multiply low
    REG_MMID   = 0x3A,  // r58 — multiply mid
    REG_MHI    = 0x3B,  // r59 — multiply high
    REG_LP_COUNT = 0x3C, // r60
    REG_LIMM   = 0x3E,  // r62 — long immediate sink (not readable)
    REG_PCL    = 0x3F,  // r63 — PC & ~3 (read-only)
};

// STATUS32 flag bit masks
enum Status32Flags {
    STATUS32_E1 = (1u << 1),   // level-1 interrupt enable
    STATUS32_E2 = (1u << 2),   // level-2 interrupt enable
    STATUS32_V  = (1u << 8),   // overflow
    STATUS32_C  = (1u << 9),   // carry
    STATUS32_N  = (1u << 10),  // negative
    STATUS32_Z  = (1u << 11),  // zero
};

// ---------------------------------------------------------------------------
// Cpu — ARCompact instruction interpreter.
//
// The public interface is minimal: reset(), step(), setBus(), regs().
// All ARCompact-specific decode logic is private.
//
// Instruction decode is STUBBED OUT — see execute16() / execute32().
// The state machine, fetch, field extraction, flag helpers, aux register
// dispatch, interrupt handling, hardware loop, and delay-slot machinery are
// all wired and correct; only the per-opcode bodies are commented TODO.
// ---------------------------------------------------------------------------
class Cpu
{
public:
    Cpu();

    void setBus(Bus *bus);

    // Set a callback to receive palette writes (AUX 0x1A).
    // EmulatorCore wires this to Ppu::auxPaletteWrite after construction.
    typedef void (*PaletteWriteFn)(void *ctx, uint32_t data);
    void setPaletteCallback(PaletteWriteFn fn, void *ctx)
    {
        m_paletteWriteFn  = fn;
        m_paletteWriteCtx = ctx;
    }

    // -----------------------------------------------------------------------
    // Fault callback — fired when the CPU encounters an unknown or illegal
    // opcode that it cannot execute.
    //
    // fn(ctx, pc, opword, isIllegal):
    //   pc        — address of the faulting instruction
    //   opword    — the raw instruction word (32-bit or 16-bit, zero-extended)
    //   isIllegal — true if the encoding is architecturally illegal (reserved
    //               field pattern); false if it is simply unimplemented here
    //               (e.g. extension group 0x06–0x0B).
    //
    // The callback runs on the emulation thread; use a queued signal or
    // atomic queue if the handler needs to reach Qt widgets.
    // -----------------------------------------------------------------------
    typedef void (*CpuFaultFn)(void *ctx, uint32_t pc,
                               uint32_t opword, bool isIllegal);
    void setFaultCallback(CpuFaultFn fn, void *ctx)
    {
        m_faultFn  = fn;
        m_faultCtx = ctx;
    }

    // Reset all registers to power-on state.  PC → 0x40000000.
    void reset();

    // Execute one instruction (or handle delay slot / sleep).
    // Returns the number of clock cycles consumed (minimum 1).
    int step();

    // Register snapshot for the RegisterWidget / debugger.
    const ArcRegs& regs() const { return m_regs; }

    // Raise an IRQ line (0–31).  Thread-safe only if called from the emu thread.
    void assertIrq(int vector);
    void deassertIrq(int vector);

    // -----------------------------------------------------------------------
    // Trace callback — called BEFORE each instruction is executed.
    //
    // fn(ctx, pc):
    //   pc — address of the instruction about to execute
    //
    // Used by Tracer to write MAME-format trace files.  Install via
    //   cpu.setTraceCallback(&Tracer::traceCallback, &myTracer);
    // Clear by passing fn=0.
    // -----------------------------------------------------------------------
    typedef void (*TraceCallbackFn)(void *ctx, uint32_t pc);
    void setTraceCallback(TraceCallbackFn fn, void *ctx)
    {
        m_traceFn  = fn;
        m_traceCtx = ctx;
    }

    // -----------------------------------------------------------------------
    // IRQ trace callback — called whenever check_interrupts() actually
    // dispatches an interrupt (i.e. an enabled pending IRQ wins priority and
    // the CPU jumps to its vector).
    //
    // fn(ctx, pc, vector):
    //   pc     — address execution was interrupted at (the PC saved to
    //            ILINK1/ILINK2)
    //   vector — IRQ vector number that fired (decimal, e.g. 25 == 0x19 ==
    //            timer0), matching MAME's own debug log convention.
    //
    // Used by Tracer to emit "[interrupted at XXXXXXXX, IRQ N]" lines so
    // traces stay diff-able across an interrupt event instead of silently
    // diverging.  Install via
    //   cpu.setIrqTraceCallback(&Tracer::irqTraceCallback, &myTracer);
    // Clear by passing fn=0.
    // -----------------------------------------------------------------------
    typedef void (*IrqTraceFn)(void *ctx, uint32_t pc, int vector);
    void setIrqTraceCallback(IrqTraceFn fn, void *ctx)
    {
        m_irqTraceFn  = fn;
        m_irqTraceCtx = ctx;
    }

    // -----------------------------------------------------------------------
    // IRQ watch callback — independent slot from IrqTraceFn above. Backs the
    // Debug -> IRQ Handling Settings... dialog, so it fires regardless of
    // whether a trace is currently open (IrqTraceFn only fires while tracing).
    //
    // Called from check_interrupts() at the same point as IrqTraceFn — after
    // the vector has been chosen but before any register state is mutated:
    //
    // fn(ctx, pc, vector):
    //   pc     — address execution was interrupted at
    //   vector — IRQ vector number that fired (decimal)
    //   return — true to request that the emulator pause immediately after
    //            this dispatch completes; false to let it run on
    //
    // When the callback returns true, step() skips fetching/executing the
    // ISR's first instruction this call (see the check right after
    // check_interrupts() below), so the pause lands exactly at the ISR's
    // vector-table entry with zero ISR instructions executed. The caller
    // (EmulatorCore) observes this via takeIrqPauseFlag() immediately after
    // step() returns and transitions the emulator to Paused.
    //
    // Install via cpu.setIrqWatchCallback(&EmulatorCore::irqWatchTrampoline, this);
    // Clear by passing fn=0.
    // -----------------------------------------------------------------------
    typedef bool (*IrqWatchFn)(void *ctx, uint32_t pc, int vector);
    void setIrqWatchCallback(IrqWatchFn fn, void *ctx)
    {
        m_irqWatchFn  = fn;
        m_irqWatchCtx = ctx;
    }

    // Read and clear the "an IRQ watch pause fired" flag. Call once per
    // step() from the emulation loop, immediately after step() returns.
    bool takeIrqPauseFlag()
    {
        bool v = m_irqPauseFired;
        m_irqPauseFired = false;
        return v;
    }

    // -----------------------------------------------------------------------
    // Stack logging — compile-time flags and callback.
    //
    // **To enable/disable:** edit kStackLogToConsole / kStackLogToTracefile
    // here in Cpu.h and recompile.  Both default to true so output is
    // immediately visible; set whichever you don't need to false.
    //
    //   kStackLogToConsole   — emit each push/pop as a console widget message
    //   kStackLogToTracefile — interleave push/pop lines into the open trace
    //                          file (no-op when no trace is active)
    //
    // Covered instructions:
    //   16-bit:  PUSH_S b / PUSH_S [blink]  (handleop16_18 case 7)
    //            POP_S  b / POP_S  [blink]  (handleop16_18 case 6)
    //   32-bit:  ST.AW  c,[sp,s9]  with aa=1, breg=SP  (handleop32_ST_r_o)
    //            LD.AB  a,[sp,s9]  with aa=2, breg=SP  (handleop32_LD_r_o)
    //
    // Log format:
    //   [PUSH rN=0xVVVVVVVV to   0xAAAAAAAA, stack position 0xSSSSSSSS]
    //   [POP  rN=0xVVVVVVVV from 0xAAAAAAAA, stack position 0xSSSSSSSS]
    //
    // Callback fn(ctx, isPush, value, addr, spAfter, regName):
    //   isPush  — true for PUSH, false for POP
    //   value   — 32-bit word pushed or popped
    //   addr    — memory address written (PUSH) or read (POP)
    //   spAfter — SP value after the instruction completes
    //   regName — name of the source (PUSH) or destination (POP) register,
    //             e.g. "r13", "blink", "gp"
    // -----------------------------------------------------------------------
    static constexpr bool kStackLogToConsole   = false;
    static constexpr bool kStackLogToTracefile = false;

    typedef void (*StackLogFn)(void *ctx, bool isPush,
                               uint32_t value, uint32_t addr, uint32_t spAfter,
                               const char *regName);
    void setStackLogCallback(StackLogFn fn, void *ctx)
    {
        m_stackLogFn  = fn;
        m_stackLogCtx = ctx;
    }

    // -----------------------------------------------------------------------
    // Watchpoints — single slot, version 1.
    //
    // A watchpoint fires whenever a bus read or write touches the watched
    // address.  Width-aware: a 32-bit access to 0x3C000000 fires if the
    // watchpoint is set on any of 0x3C000000–0x3C000003.
    //
    // The callback is invoked from the emulation thread; use a queued
    // connection or thread-safe mechanism if the handler touches Qt objects.
    //
    // fn(ctx, isWrite, accessAddr, value, pc):
    //   isWrite    — true for writes, false for reads
    //   accessAddr — the exact watchpoint address (not the base of the access)
    //   value      — full value read or written by the instruction
    //   pc         — program counter at time of access
    //
    // Performance: when no watchpoint is installed (m_wpFn == 0) the check
    // in READ*/WRITE* is a single null-pointer test that branch-predicts as
    // not-taken; there is no measurable overhead compared to pre-watchpoint
    // builds.
    // -----------------------------------------------------------------------
    typedef void (*WatchpointHitFn)(void *ctx, bool isWrite,
                                    uint32_t accessAddr, uint32_t value,
                                    uint32_t pc);

    // Arm the watchpoint.  Pass onRead=true and/or onWrite=true to select
    // which access types trigger the callback.
    void setWatchpoint(uint32_t addr, bool onRead, bool onWrite,
                       WatchpointHitFn fn, void *ctx)
    {
        m_wpAddr    = addr;
        m_wpOnRead  = onRead;
        m_wpOnWrite = onWrite;
        m_wpFn      = fn;
        m_wpCtx     = ctx;
    }

    // Disarm the watchpoint; subsequent bus accesses are not checked.
    void clearWatchpoint()
    {
        m_wpFn = 0;
    }

    bool watchpointActive() const { return m_wpFn != 0; }

    // -----------------------------------------------------------------------
    // Run-For memory condition — second independent single-slot watchpoint,
    // dedicated to the "Run For / Until..." memory read/write ending
    // condition.  Kept separate from the notify-only watchpoint above so
    // the two can be armed on different addresses at the same time without
    // stepping on each other.
    //
    // Detection has to happen from inside READ*/WRITE* (same interception
    // point as the notify watchpoint above), because that's the only place
    // the actual access address and value are known.  But the pause itself
    // can't happen mid-instruction — many instructions issue several bus
    // accesses (PUSH/POP of multiple registers, DMA-driven copies, etc.)
    // and stopping partway through one would leave the CPU in a state that
    // was never real.  So, like the IRQ watch flag, a hit just sets a
    // "fired" flag; step() leaves it set for the caller to observe via
    // takeRunForMemPauseFlag() immediately after step() returns, i.e. once
    // the triggering instruction has fully retired. PC at that point sits
    // on the *next* instruction — the natural place to resume from if the
    // user's plan is to start a trace right after the hit.
    //
    // enforceValue / requiredValue (writes only): after a qualifying
    // write, the four bytes starting at the watched address are re-read
    // from the bus in ascending-address order — the same left-to-right
    // order the hex editor displays them in — and packed into a 32-bit
    // value the same way (first byte = most significant). This is
    // compared against requiredValue. Re-reading from the bus instead of
    // trusting the write's own value/width means the check works the same
    // way regardless of whether the qualifying write was a byte,
    // half-word, or word store.
    // -----------------------------------------------------------------------
    void setRunForMemCondition(uint32_t addr, bool onRead, bool onWrite,
                                bool enforceValue, uint32_t requiredValue)
    {
        m_rfmAddr          = addr;
        m_rfmOnRead        = onRead;
        m_rfmOnWrite       = onWrite;
        m_rfmEnforceValue  = enforceValue;
        m_rfmRequiredValue = requiredValue;
        m_rfmActive        = true;
        m_rfmFired         = false;
    }

    // Disarm the run-for memory condition; subsequent bus accesses are not checked.
    void clearRunForMemCondition()
    {
        m_rfmActive = false;
        m_rfmFired  = false;
    }

    bool runForMemConditionActive() const { return m_rfmActive; }

    // Read and clear the "run-for memory condition fired" flag.  Call once
    // per step() from the emulation loop, immediately after step() returns
    // (same pattern as takeIrqPauseFlag()).
    bool takeRunForMemPauseFlag()
    {
        bool v = m_rfmFired;
        m_rfmFired = false;
        return v;
    }

    // Details of the access that satisfied the condition — valid only in
    // the same step() call where takeRunForMemPauseFlag() returned true.
    bool     runForMemHitIsWrite() const { return m_rfmHitIsWrite; }
    uint32_t runForMemHitAddr()    const { return m_rfmHitAddr; }
    uint32_t runForMemHitPc()      const { return m_rfmHitPc; }


    // Palette data written via AUX 0x1A — read by Ppu::renderFrame()
    const uint16_t *paletteData() const { return m_aux1a_data; }

private:
    // -----------------------------------------------------------------------
    // Hardware state
    // -----------------------------------------------------------------------
    ArcRegs  m_regs;
    Bus     *m_bus;

    // -----------------------------------------------------------------------
    // Leapster-specific AUX state
    //
    // AUX 0x1A is the palette write register with auto-increment.
    // The BIOS loads 0x800 palette entries on boot.  We store them here
    // so Ppu::renderFrame() can read them via paletteData() / paletteEntry().
    // -----------------------------------------------------------------------
    uint16_t m_aux1a_data[0x800];  // raw RGB444 words (2048 entries)
    int      m_aux1a_pointer;      // auto-increments on each AUX 0x1A write

    // Palette write callback — wired by EmulatorCore to Ppu::auxPaletteWrite
    PaletteWriteFn m_paletteWriteFn;
    void          *m_paletteWriteCtx;

    // Fault callback — wired by EmulatorCore to emit consoleMessage/error
    CpuFaultFn m_faultFn;
    void      *m_faultCtx;

    // Trace callback — wired by EmulatorCore to Tracer::traceCallback
    TraceCallbackFn m_traceFn;
    void           *m_traceCtx;

    // IRQ trace callback — wired by EmulatorCore to Tracer::irqTraceCallback
    IrqTraceFn m_irqTraceFn;
    void      *m_irqTraceCtx;

    // IRQ watch callback — wired by EmulatorCore to irqWatchTrampoline; backs
    // Debug -> IRQ Handling Settings... independent of tracing.
    IrqWatchFn m_irqWatchFn;
    void      *m_irqWatchCtx;

    // Set true by check_interrupts() when m_irqWatchFn returns true for the
    // IRQ just dispatched; consumed by EmulatorCore via takeIrqPauseFlag().
    bool m_irqPauseFired;

    // Stack log callback — wired by EmulatorCore to stackLogTrampoline
    StackLogFn m_stackLogFn;
    void      *m_stackLogCtx;

    // Watchpoint (single slot) — null m_wpFn means disabled (zero-cost fast path)
    WatchpointHitFn m_wpFn;
    void           *m_wpCtx;
    uint32_t        m_wpAddr;
    bool            m_wpOnRead;
    bool            m_wpOnWrite;

    // Run-For memory condition (single slot, independent of the watchpoint
    // above) — see setRunForMemCondition() for the full explanation.
    bool            m_rfmActive;
    uint32_t        m_rfmAddr;
    bool            m_rfmOnRead;
    bool            m_rfmOnWrite;
    bool            m_rfmEnforceValue;
    uint32_t        m_rfmRequiredValue;
    bool            m_rfmFired;
    bool            m_rfmHitIsWrite;
    uint32_t        m_rfmHitAddr;
    uint32_t        m_rfmHitPc;

    // Checks a single access against the armed run-for memory condition
    // and sets m_rfmFired (+ hit details) if it matches. accessBase is the
    // bus address the access started at; width is 1/2/4. Called from
    // READ8/16/32 and WRITE8/16/32 right after the underlying bus op, the
    // same way the notify watchpoint check is.
    void checkRunForMemHit(bool isWrite, uint32_t accessBase, uint32_t width);

    // -----------------------------------------------------------------------
    // Memory access helpers (match MAME naming conventions)
    //
    // ARCompact note: the Leapster ignores misaligned bits on 32-bit reads
    // (confirmed on Leapster 2 hardware by toadster172).  We replicate that
    // by masking the address before forwarding to the bus.
    // -----------------------------------------------------------------------
    uint8_t  READ8 (uint32_t addr);
    uint16_t READ16(uint32_t addr);
    uint32_t READ32(uint32_t addr);
    void     WRITE8 (uint32_t addr, uint8_t  val);
    void     WRITE16(uint32_t addr, uint16_t val);
    void     WRITE32(uint32_t addr, uint32_t val);

    // Auxiliary register bus (separate address space from main memory)
    uint32_t READAUX (uint32_t auxAddr);
    void     WRITEAUX(uint32_t auxAddr, uint32_t val);

    // -----------------------------------------------------------------------
    // PC management
    //
    // set_pc() keeps REG_PCL in sync (PCL = PC & ~3).
    // -----------------------------------------------------------------------
    void set_pc(uint32_t newPc)
    {
        m_regs.pc             = newPc;
        m_regs.regs[REG_PCL]  = newPc & 0xFFFFFFFCu;
    }

    // -----------------------------------------------------------------------
    // Long-immediate helpers
    //
    // When breg or creg == REG_LIMM (0x3E), the next 4 bytes after the
    // instruction word are the 32-bit immediate.  We load it into
    // regs[REG_LIMM] at decode time so execute logic reads it normally.
    //
    // Returns total instruction size in bytes (4 without LIMM, 8 with).
    // -----------------------------------------------------------------------
    void get_limm_32bit()
    {
        // For a 32-bit instruction, LIMM is at PC+4 / PC+6
        m_regs.regs[REG_LIMM]  = static_cast<uint32_t>(READ16(m_regs.pc + 4)) << 16;
        m_regs.regs[REG_LIMM] |= READ16(m_regs.pc + 6);
    }

    void get_limm_16bit()
    {
        // For a 16-bit instruction, LIMM is at PC+2 / PC+4
        m_regs.regs[REG_LIMM]  = static_cast<uint32_t>(READ16(m_regs.pc + 2)) << 16;
        m_regs.regs[REG_LIMM] |= READ16(m_regs.pc + 4);
    }

    // check_limm: loads LIMM if needed, returns instruction size (4 or 8).
    // Single-register version (for opcodes with one reg field that might be LIMM)
    int check_limm(uint8_t reg)
    {
        if (reg == REG_LIMM) { get_limm_32bit(); return 8; }
        return 4;
    }

    // Two-register version (if either is LIMM, load it once)
    int check_limm(uint8_t breg, uint8_t creg)
    {
        if (breg == REG_LIMM || creg == REG_LIMM) { get_limm_32bit(); return 8; }
        return 4;
    }

    // 16-bit opcode version
    int check_limm16(uint8_t hreg)
    {
        if (hreg == REG_LIMM) { get_limm_16bit(); return 6; }
        return 2;
    }

    // -----------------------------------------------------------------------
    // Bit-extraction helpers for 32-bit instructions
    // (match arcompact_common.h exactly)
    // -----------------------------------------------------------------------

    // Destination register field [5:0]
    static uint8_t f32_areg(uint32_t op)  { return static_cast<uint8_t>(op & 0x3Fu); }

    // Source B register — split across bits [26:24] and [14:12]
    static uint8_t f32_breg(uint32_t op)
    {
        return static_cast<uint8_t>(((op >> 24) & 0x07u) | (((op >> 12) & 0x07u) << 3));
    }

    // Source C register field [11:6]
    static uint8_t f32_creg(uint32_t op)  { return static_cast<uint8_t>((op >> 6) & 0x3Fu); }

    // F flag (set flags) — bit 15
    static bool f32_F(uint32_t op)        { return (op & (1u << 15)) != 0; }

    // Operand format / mode — bits [23:22]
    static uint8_t f32_p(uint32_t op)     { return static_cast<uint8_t>((op >> 22) & 0x03u); }

    // Condition code — bits [4:0]
    static uint8_t f32_condition(uint32_t op) { return static_cast<uint8_t>(op & 0x1Fu); }

    // Unsigned 6-bit immediate — bits [11:6]
    static uint32_t f32_u6(uint32_t op)   { return (op >> 6) & 0x3Fu; }

    // Signed 12-bit immediate — bits [5:0] are the high 6, bits [11:6] are the low 6
    static int32_t f32_s12(uint32_t op)
    {
        uint32_t raw = ((op & 0x3Fu) << 6) | ((op >> 6) & 0x3Fu);
        // sign-extend from 12 bits
        return (raw & 0x800u) ? static_cast<int32_t>(raw | 0xFFFFF000u)
                              : static_cast<int32_t>(raw);
    }

    // -----------------------------------------------------------------------
    // Bit-extraction helpers for 16-bit instructions
    // -----------------------------------------------------------------------

    // 16-bit opcodes address only r0–r3 and r12–r15 via 3-bit fields.
    // common_expand_reg maps 0–3 → r0–r3, 4–7 → r12–r15.
    static uint8_t expand_reg16(uint8_t reg3)
    {
        return (reg3 > 3u) ? (reg3 + 8u) : reg3;
    }

    // b-reg [10:8] in 16-bit opcode, expanded
    static uint8_t f16_breg(uint16_t op) { return expand_reg16((op >> 8) & 0x07u); }

    // c-reg [7:5] in 16-bit opcode, expanded
    static uint8_t f16_creg(uint16_t op) { return expand_reg16((op >> 5) & 0x07u); }

    // a-reg [2:0] in 16-bit opcode, expanded
    static uint8_t f16_areg(uint16_t op) { return expand_reg16(op & 0x07u); }

    // "h" register field used in group 0x0E — bits [2:0] and [7:5] combined
    // to form a full 6-bit index into the 64-entry register file
    static uint8_t f16_hreg(uint16_t op)
    {
        return static_cast<uint8_t>(((op & 0x07u) << 3) | ((op >> 5) & 0x07u));
    }

    // Small unsigned immediates
    static uint32_t f16_u3(uint16_t op) { return op & 0x07u; }
    static uint32_t f16_u5(uint16_t op) { return op & 0x1Fu; }
    static uint32_t f16_u7(uint16_t op) { return op & 0x7Fu; }
    static uint32_t f16_u8(uint16_t op) { return op & 0xFFu; }

    // 9-bit signed immediate — sign-extend from bit 8
    static int32_t f16_s9(uint16_t op)
    {
        uint32_t raw = op & 0x1FFu;
        return (raw & 0x100u) ? static_cast<int32_t>(raw | 0xFFFFFF00u)
                              : static_cast<int32_t>(raw);
    }

    // -----------------------------------------------------------------------
    // STATUS32 flag helpers
    // -----------------------------------------------------------------------
    void  flag_set_Z()  { m_regs.status32 |=  STATUS32_Z; }
    void  flag_clr_Z()  { m_regs.status32 &= ~STATUS32_Z; }
    bool  flag_Z() const { return (m_regs.status32 & STATUS32_Z) != 0; }

    void  flag_set_N()  { m_regs.status32 |=  STATUS32_N; }
    void  flag_clr_N()  { m_regs.status32 &= ~STATUS32_N; }
    bool  flag_N() const { return (m_regs.status32 & STATUS32_N) != 0; }

    void  flag_set_C()  { m_regs.status32 |=  STATUS32_C; }
    void  flag_clr_C()  { m_regs.status32 &= ~STATUS32_C; }
    bool  flag_C() const { return (m_regs.status32 & STATUS32_C) != 0; }

    void  flag_set_V()  { m_regs.status32 |=  STATUS32_V; }
    void  flag_clr_V()  { m_regs.status32 &= ~STATUS32_V; }
    bool  flag_V() const { return (m_regs.status32 & STATUS32_V) != 0; }

    // Update N and Z from a result word
    void flags_nz(uint32_t result)
    {
        if (result & 0x80000000u) flag_set_N(); else flag_clr_N();
        if (result == 0u)         flag_set_Z(); else flag_clr_Z();
    }

    // Update N, Z, C, V for addition (b + c = result)
    void flags_add(uint32_t result, uint32_t b, uint32_t c)
    {
        flags_nz(result);
        // Carry: result wrapped below b
        if (result < b) flag_set_C(); else flag_clr_C();
        // Overflow: same-sign operands produced different-sign result
        if ((b & 0x80000000u) == (c & 0x80000000u) &&
            (result & 0x80000000u) != (b & 0x80000000u))
            flag_set_V();
        else
            flag_clr_V();
    }

    // Update N, Z, C, V for subtraction (b - c = result)
    void flags_sub(uint32_t result, uint32_t b, uint32_t c)
    {
        flags_nz(result);
        // Carry (borrow): result wrapped above b
        if (result > b) flag_set_C(); else flag_clr_C();
        // Overflow: different-sign operands produced wrong-sign result
        if ((b & 0x80000000u) != (c & 0x80000000u) &&
            (result & 0x80000000u) != (b & 0x80000000u))
            flag_set_V();
        else
            flag_clr_V();
    }

    // -----------------------------------------------------------------------
    // Condition code evaluation (ARCompact table, matches MAME exactly)
    // -----------------------------------------------------------------------
    bool check_condition(uint8_t cc);

    // -----------------------------------------------------------------------
    // Interrupt / exception handling
    // -----------------------------------------------------------------------
    void check_interrupts();

    // -----------------------------------------------------------------------
    // Top-level decode
    //
    // get_instruction(firstHalfword):
    //   Inspects bits [15:11] of the first halfword to determine whether this
    //   is a 16-bit or 32-bit instruction, fetches the second halfword if
    //   needed, then dispatches.  Returns the new PC after execution.
    // -----------------------------------------------------------------------
    uint32_t get_instruction(uint16_t op);

    // -----------------------------------------------------------------------
    // 32-bit opcode handlers — each returns the new PC.
    //
    // Naming convention mirrors MAME:
    //   handleop32_XXX  — fully handled (or intentionally stubbed)
    //   The general-form helpers take a function pointer to the ALU operation.
    // -----------------------------------------------------------------------

    // Opcode group 0x00 — Branch (conditional / unconditional)
    uint32_t handleop32_B_cc_D_s21(uint32_t op);   // B<cc><.d> s21
    uint32_t handleop32_B_D_s25(uint32_t op);       // B<.d> s25

    // Opcode group 0x01 — Branch & Link / Branch on Compare
    uint32_t handleop32_BL_cc_d_s21(uint32_t op);
    uint32_t handleop32_BL_d_s25(uint32_t op);
    uint32_t handleop32_BRxx_reg_reg(uint32_t op, uint8_t cond);
    uint32_t handleop32_BRxx_reg_imm(uint32_t op, uint8_t cond);

    // Opcode group 0x02 — Load (register + offset)
    uint32_t handleop32_LD_r_o(uint32_t op);

    // Opcode group 0x03 — Store (register + offset)
    uint32_t handleop32_ST_r_o(uint32_t op);

    // Opcode group 0x04 — General ALU / shifts / jumps / aux / loop
    uint32_t handleop32_general_alu(uint32_t op);  // dispatcher for 0x04 sub-opcodes

    // Jump helpers (used by group 0x04 J/JL opcodes)
    uint32_t handle_jump_to_addr    (bool delay, bool link, uint32_t addr,     uint32_t next);
    uint32_t handle_jump_to_register(bool delay, bool link, uint32_t regIndex, uint32_t next, int /*flag*/);

    // LR / SR — auxiliary register load/store
    uint32_t handleop32_LR(uint32_t op);
    uint32_t handleop32_SR(uint32_t op);

    // LP — hardware loop setup
    uint32_t handleop32_LP(uint32_t op);

    // MOV
    uint32_t handleop32_MOV(uint32_t op);

    // FLAG — write STATUS32 from register/immediate
    uint32_t handleop32_FLAG(uint32_t op);

    // EX — atomic exchange
    uint32_t handleop32_EX(uint32_t op);

    // SLEEP / SWI / SYNC / RTIE / BRK
    uint32_t handleop32_SLEEP(uint32_t op);
    uint32_t handleop32_SWI  (uint32_t op);
    uint32_t handleop32_SYNC (uint32_t op);
    uint32_t handleop32_RTIE (uint32_t op);
    uint32_t handleop32_BRK  (uint32_t op);

    // LDrr — load with register-register address (group 0x04 sub 0x30–0x3F)
    uint32_t handleop32_LDrr(uint32_t op, int Z, int X);

    // Opcode group 0x05 — DSP / extended arithmetic (MAME group 05)
    uint32_t handleop32_ext05(uint32_t op);

    // Opcode groups 0x06–0x0B — extension slots (stub/unimplemented)
    uint32_t handleop32_ext_unimpl(uint32_t op, uint8_t major);

    // -----------------------------------------------------------------------
    // 16-bit opcode handlers — each returns the new PC.
    //
    // Groups are named by their top 5 bits (instruction[15:11]):
    //   0x0C  LD_S / LDB_S / LDW_S / ADD_S  (3-reg)
    //   0x0D  ADD_S/SUB_S/ASL_S/ASR_S  (u3 immediate)
    //   0x0E  MOV_S / ADD_S / CMP_S / J_S / JL_S  (h-register)
    //   0x0F  General compact ops
    //   0x12–0x16  LD_S with various addressing modes
    //   0x17  Store compact
    //   0x18  SP-relative load/store/add
    //   0x19  GP-relative / PCL-relative
    //   0x1A  MOV_S b,u8 / ADD_S / CMP_S / branch
    //   0x1B  Branch compact (B_S / BEQ_S / BNE_S)
    //   0x1C  BL_S
    //   0x1D–0x1F  Branch on compare compact
    // -----------------------------------------------------------------------

    // 16-bit dispatch — called from get_instruction() for instructions >= 0x0C
    uint32_t dispatch16(uint16_t op, uint8_t grp);

    // Stubs for each group (fill in one at a time as testing requires)
    uint32_t handleop16_0c(uint16_t op); // LD_S a,b,c / LDB_S / LDW_S / ADD_S
    uint32_t handleop16_0d(uint16_t op); // ADD_S c,b,u3 / SUB_S / ASL_S / ASR_S
    uint32_t handleop16_0e(uint16_t op); // MOV_S / ADD_S / CMP_S / J_S / JL_S (h-reg)
    uint32_t handleop16_0f(uint16_t op); // General compact (SOPs, traps, NOP, etc.)
    uint32_t handleop16_12to16(uint16_t op, uint8_t grp); // LD_S with offsets
    uint32_t handleop16_17(uint16_t op); // ST_S / STB_S / STW_S
    uint32_t handleop16_18(uint16_t op); // SP-relative
    uint32_t handleop16_19(uint16_t op); // GP/PCL-relative
    uint32_t handleop16_1a(uint16_t op); // LD_S b,[pcl,u10]
    uint32_t handleop16_1b(uint16_t op); // MOV_S b,u8
    uint32_t handleop16_1c(uint16_t op); // ADD_S b,b,u7 / CMP_S b,u7
    uint32_t handleop16_1d(uint16_t op); // BREQ_S / BRNE_S b,0,s8
    uint32_t handleop16_1e(uint16_t op); // B_S / BEQ_S / BNE_S / Bcc_S
    uint32_t handleop16_1f(uint16_t op); // BL_S s13

    // -----------------------------------------------------------------------
    // Auxiliary register dispatch
    // -----------------------------------------------------------------------
    uint32_t auxRead (uint32_t addr);
    void     auxWrite(uint32_t addr, uint32_t val);

    // Sleep/debug flag helpers
    bool  is_sleeping() const { return (m_regs.debug & (1u << 23)) != 0; }
    void  set_sleep()         { m_regs.debug |=  (1u << 23); }
    void  clear_sleep()       { m_regs.debug &= ~(1u << 23); }
};

#endif // CPU_H