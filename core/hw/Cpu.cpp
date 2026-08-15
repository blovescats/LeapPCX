#include "Cpu.h"
#include "Bus.h"

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------
static const uint32_t RESET_VECTOR    = 0x40000000u;
static const uint32_t DEFAULT_RAM_TOP = 0x3C200000u; // top of default 2 MB RAM

// ---------------------------------------------------------------------------
// arcRegName — human-readable register name for stack logging.
// Returns a string literal for register indices 0-63.
// ---------------------------------------------------------------------------
static const char *arcRegName(uint8_t reg)
{
    static const char * const names[64] = {
        "r0",  "r1",  "r2",  "r3",  "r4",  "r5",  "r6",  "r7",
        "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15",
        "r16", "r17", "r18", "r19", "r20", "r21", "r22", "r23",
        "r24", "r25", "gp",  "fp",  "sp",  "ilink1", "ilink2", "blink",
        "r32", "r33", "r34", "r35", "r36", "r37", "r38", "r39",
        "r40", "r41", "r42", "r43", "r44", "r45", "r46", "r47",
        "r48", "r49", "r50", "r51", "r52", "r53", "r54", "r55",
        "r56", "mlo", "mmid","mhi", "lp_count","r61","limm","pcl"
    };
    return (reg < 64) ? names[reg] : "???";
}

// Convenience macro — fire the stack log callback when at least one
// destination is active and the callback pointer has been installed.
#define STACK_LOG(isPush_, value_, addr_, spAfter_, regName_)          \
    do {                                                               \
        if (m_stackLogFn &&                                            \
            (Cpu::kStackLogToConsole || Cpu::kStackLogToTracefile))    \
        {                                                              \
            m_stackLogFn(m_stackLogCtx, (isPush_), (value_),          \
                         (addr_), (spAfter_), (regName_));             \
        }                                                              \
    } while (0)

// ---------------------------------------------------------------------------
// Construction / reset
// ---------------------------------------------------------------------------

Cpu::Cpu()
    : m_bus(0)
    , m_aux1a_pointer(0)
    , m_paletteWriteFn(0)
    , m_paletteWriteCtx(0)
    , m_faultFn(0)
    , m_faultCtx(0)
    , m_traceFn(0)
    , m_traceCtx(0)
    , m_irqTraceFn(0)
    , m_irqTraceCtx(0)
    , m_irqWatchFn(0)
    , m_irqWatchCtx(0)
    , m_irqPauseFired(false)
    , m_stackLogFn(0)
    , m_stackLogCtx(0)
    , m_wpFn(0)
    , m_wpCtx(0)
    , m_wpAddr(0)
    , m_wpOnRead(false)
    , m_wpOnWrite(false)
    , m_rfmActive(false)
    , m_rfmAddr(0)
    , m_rfmOnRead(false)
    , m_rfmOnWrite(false)
    , m_rfmEnforceValue(false)
    , m_rfmRequiredValue(0)
    , m_rfmFired(false)
    , m_rfmHitIsWrite(false)
    , m_rfmHitAddr(0)
    , m_rfmHitPc(0)
{
    for (int i = 0; i < 0x800; ++i) m_aux1a_data[i] = 0;
    reset();
}

void Cpu::setBus(Bus *bus)
{
    m_bus = bus;
}

void Cpu::reset()
{
    m_regs = ArcRegs();                   // zero-init all fields
    m_regs.regs[REG_SP] = DEFAULT_RAM_TOP; // SP → top of RAM
    set_pc(RESET_VECTOR);
    m_regs.allow_loop_check = true;

    // MAME arcompact device_reset():
    //   m_pc = m_INTVECTORBASE = m_default_vector_base  (= 0x40000000 for Leapster)
    //   m_AUX_IRQ_LEV = 0x000000c0  (vectors 6+7 are level-2 by default)
    // Without these, every IRQ dispatches to 0x00000000+vector*8 (wrong) and
    // the priority level assignments are completely wrong.
    m_regs.intvectorbase = 0x40000000u;
    m_regs.aux_irq_lev   = 0x000000C0u;

    // Reset Leapster-specific AUX state
    for (int i = 0; i < 0x800; ++i) m_aux1a_data[i] = 0;
    m_aux1a_pointer = 0;
}

// ---------------------------------------------------------------------------
// IRQ line control
// ---------------------------------------------------------------------------

void Cpu::assertIrq(int vector)
{
    if (vector >= 0 && vector < 32)
        m_regs.pending_ints |= (1u << vector);
}

void Cpu::deassertIrq(int vector)
{
    if (vector >= 0 && vector < 32)
        m_regs.pending_ints &= ~(1u << vector);
}

// ---------------------------------------------------------------------------
// Memory access — thin wrappers that enforce alignment rules.
//
// ARCompact on Leapster: misaligned 32-bit reads mask the low bits silently
// (confirmed on Leapster 2 hardware).  16-bit reads mask bit 0.
// ---------------------------------------------------------------------------

uint8_t Cpu::READ8(uint32_t addr)
{
    uint8_t val = m_bus->read8(addr);
    if (m_wpFn && m_wpOnRead && addr == m_wpAddr)
        m_wpFn(m_wpCtx, false, addr, val, m_regs.pc);
    if (m_rfmActive) checkRunForMemHit(false, addr, 1);
    return val;
}

uint16_t Cpu::READ16(uint32_t addr)
{
    addr &= 0xFFFFFFFEu;
    uint16_t val = m_bus->read16(addr);
    if (m_wpFn && m_wpOnRead && m_wpAddr >= addr && m_wpAddr < addr + 2u)
        m_wpFn(m_wpCtx, false, m_wpAddr, val, m_regs.pc);
    if (m_rfmActive) checkRunForMemHit(false, addr, 2);
    return val;
}

uint32_t Cpu::READ32(uint32_t addr)
{
    addr &= 0xFFFFFFFCu;
    uint32_t val = m_bus->read32(addr);
    if (m_wpFn && m_wpOnRead && m_wpAddr >= addr && m_wpAddr < addr + 4u)
        m_wpFn(m_wpCtx, false, m_wpAddr, val, m_regs.pc);
    if (m_rfmActive) checkRunForMemHit(false, addr, 4);
    return val;
}

void Cpu::WRITE8(uint32_t addr, uint8_t val)
{
    m_bus->write8(addr, val);
    if (m_wpFn && m_wpOnWrite && addr == m_wpAddr)
        m_wpFn(m_wpCtx, true, addr, val, m_regs.pc);
    if (m_rfmActive) checkRunForMemHit(true, addr, 1);
}

void Cpu::WRITE16(uint32_t addr, uint16_t val)
{
    addr &= 0xFFFFFFFEu;
    m_bus->write16(addr, val);
    if (m_wpFn && m_wpOnWrite && m_wpAddr >= addr && m_wpAddr < addr + 2u)
        m_wpFn(m_wpCtx, true, m_wpAddr, val, m_regs.pc);
    if (m_rfmActive) checkRunForMemHit(true, addr, 2);
}

void Cpu::WRITE32(uint32_t addr, uint32_t val)
{
    addr &= 0xFFFFFFFCu;
    m_bus->write32(addr, val);
    if (m_wpFn && m_wpOnWrite && m_wpAddr >= addr && m_wpAddr < addr + 4u)
        m_wpFn(m_wpCtx, true, m_wpAddr, val, m_regs.pc);
    if (m_rfmActive) checkRunForMemHit(true, addr, 4);
}

// ---------------------------------------------------------------------------
// checkRunForMemHit() — see the comment on setRunForMemCondition() in
// Cpu.h for the full rationale (fired-flag instead of an inline pause,
// enforceValue re-reads the bus instead of trusting the write's own
// value/width).
// ---------------------------------------------------------------------------
void Cpu::checkRunForMemHit(bool isWrite, uint32_t accessBase, uint32_t width)
{
    if (m_rfmFired) return; // already latched this step(); don't overwrite the hit details
    if (isWrite && !m_rfmOnWrite) return;
    if (!isWrite && !m_rfmOnRead) return;
    if (m_rfmAddr < accessBase || m_rfmAddr >= accessBase + width) return;

    if (isWrite && m_rfmEnforceValue) {
        uint32_t b0 = m_bus->read8(m_rfmAddr + 0);
        uint32_t b1 = m_bus->read8(m_rfmAddr + 1);
        uint32_t b2 = m_bus->read8(m_rfmAddr + 2);
        uint32_t b3 = m_bus->read8(m_rfmAddr + 3);
        // Packed in the same left-to-right (ascending address) order the
        // hex editor displays them, so it matches a value typed by reading
        // straight off the hex viewer — NOT the write's own native value.
        uint32_t seen = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;
        if (seen != m_rfmRequiredValue) return;
    }

    m_rfmFired      = true;
    m_rfmHitIsWrite = isWrite;
    m_rfmHitAddr    = m_rfmAddr;
    m_rfmHitPc      = m_regs.pc;
}

// ---------------------------------------------------------------------------
// Auxiliary register access
//
// ARCompact has a separate auxiliary register address space (accessed via
// LR / SR instructions, not main memory).  We route to it here.
// ---------------------------------------------------------------------------

uint32_t Cpu::READAUX(uint32_t addr)
{
    return auxRead(addr);
}

void Cpu::WRITEAUX(uint32_t addr, uint32_t val)
{
    auxWrite(addr, val);
}

uint32_t Cpu::auxRead(uint32_t addr)
{
    switch (addr)
    {
    case 0x002: return m_regs.lp_start & 0xFFFFFFFEu;   // LP_START
    case 0x003: return m_regs.lp_end   & 0xFFFFFFFEu;   // LP_END
    case 0x00A: return m_regs.status32;                   // STATUS32 (read-only)
    case 0x00B: return m_regs.status32_l1;                // STATUS32_L1
    case 0x00C: return m_regs.status32_l2;                // STATUS32_L2
    case 0x021: return m_regs.timer[0][0];                // TIMER0 COUNT
    case 0x022: return m_regs.timer[0][1];                // TIMER0 CTRL
    case 0x023: return m_regs.timer[0][2];                // TIMER0 LIMIT
    case 0x025: return m_regs.intvectorbase & 0xFFFFFC00u; // INTVECTORBASE
    case 0x043: return m_regs.aux_irq_lv12;               // AUX_IRQ_LV12
    case 0x100: return m_regs.timer[1][0];                // TIMER1 COUNT
    case 0x101: return m_regs.timer[1][1];                // TIMER1 CTRL
    case 0x102: return m_regs.timer[1][2];                // TIMER1 LIMIT
    case 0x200: return 0;                                  // AUX_IRQ_LVL (write-only, reads 0)

    // -----------------------------------------------------------------------
    // Leapster-specific AUX registers (from MAME leapster_aux address map)
    // -----------------------------------------------------------------------
    case 0x011: return 0;   // aux 0x11: unknown, returns 0 while palette loading
    case 0x01B: return 0;   // aux 0x1B: unknown, returns 0 while palette loading
    case 0x048: return 0;   // aux 0x48: unknown

    default:    return 0;
    }
}

void Cpu::auxWrite(uint32_t addr, uint32_t val)
{
    switch (addr)
    {
    case 0x002: m_regs.lp_start = val & 0xFFFFFFFEu; break;  // LP_START
    case 0x003: m_regs.lp_end   = val & 0xFFFFFFFEu; break;  // LP_END
    case 0x00B: m_regs.status32_l1 = val; break;              // STATUS32_L1
    case 0x00C: m_regs.status32_l2 = val; break;              // STATUS32_L2
    case 0x012:                                                // MULHI write
        m_regs.regs[REG_MHI] = val;
        break;
    case 0x021: m_regs.timer[0][0] = val; break;  // TIMER0 COUNT
    case 0x022: m_regs.timer[0][1] = val; break;  // TIMER0 CTRL
    case 0x023: m_regs.timer[0][2] = val; break;  // TIMER0 LIMIT
    case 0x025:
        m_regs.intvectorbase = val & 0xFFFFFC00u;
        break;
    case 0x043:
        // Writing a 1 clears the corresponding pending-level flag
        if (val & 0x01u) m_regs.aux_irq_lv12 &= ~0x01u;
        if (val & 0x02u) m_regs.aux_irq_lv12 &= ~0x02u;
        break;
    case 0x100: m_regs.timer[1][0] = val; break;  // TIMER1 COUNT
    case 0x101: m_regs.timer[1][1] = val; break;  // TIMER1 CTRL
    case 0x102: m_regs.timer[1][2] = val; break;  // TIMER1 LIMIT
    case 0x200:
        m_regs.aux_irq_lev = val;
        break;

    // -----------------------------------------------------------------------
    // Leapster-specific AUX registers (from MAME leapster_aux address map)
    // -----------------------------------------------------------------------

    // aux 0x10: unknown (MAME no-op)
    case 0x010:
        break;

    // aux 0x11: unknown — written alongside 0x1A during palette load (MAME no-op)
    case 0x011:
        break;

    // aux 0x1A: palette write with auto-increment
    //
    // The BIOS loads 0x800 (2048) palette entries on boot.  Each write stores
    // one entry and advances an internal pointer.  Format: xRRR GGGG BBBB xxxx
    // (12-bit RGB444, bits [14:12]=R [11:8]=G [7:4]=B).
    //
    // We forward this to the PPU palette table.  The PPU already has a
    // paletteWrite(index, rgb444) method — but it doesn't exist yet (we'll
    // add it as a simple array in Ppu.h).  For now we store the raw values
    // and the Ppu::renderFrame() consults them.
    //
    // This matches MAME leapster_aux001a_w exactly.
    case 0x01A:
        m_aux1a_data[m_aux1a_pointer & 0x7FFu] = static_cast<uint16_t>(val);
        m_aux1a_pointer++;
        if (m_paletteWriteFn)
            m_paletteWriteFn(m_paletteWriteCtx, val);
        break;

    // aux 0x1B: unknown — read after palette writes (MAME no-op)
    case 0x01B:
        break;

    // aux 0x47 / 0x48 / 0x4B: unknown (MAME logs + no-ops)
    case 0x047:
    case 0x048:
    case 0x04B:
        break;

    default:
        break;
    }
}

// ---------------------------------------------------------------------------
// Condition code evaluation
//
// Mirrors arcompact_helper.ipp check_condition() exactly.
// ---------------------------------------------------------------------------

bool Cpu::check_condition(uint8_t cc)
{
    switch (cc & 0x1Fu)
    {
    case 0x00: return true;                          // AL — always
    case 0x01: return  flag_Z();                     // EQ — zero
    case 0x02: return !flag_Z();                     // NE — non-zero
    case 0x03: return !flag_N();                     // PL — positive
    case 0x04: return  flag_N();                     // MI — negative
    case 0x05: return  flag_C();                     // CS/LO — carry set
    case 0x06: return !flag_C();                     // CC/HS — carry clear
    case 0x07: return  flag_V();                     // VS — overflow set
    case 0x08: return !flag_V();                     // VC — overflow clear
    case 0x09: return (flag_N() == flag_V()) && !flag_Z(); // GT
    case 0x0A: return  flag_N() == flag_V();         // GE
    case 0x0B: return  flag_N() != flag_V();         // LT
    case 0x0C: return  flag_Z() || (flag_N() != flag_V()); // LE
    case 0x0D: return !flag_C() && !flag_Z();        // HI
    case 0x0E: return  flag_C() ||  flag_Z();        // LS
    case 0x0F: return !flag_N() && !flag_Z();        // PNZ
    default:   return false;                          // reserved
    }
}

// ---------------------------------------------------------------------------
// Interrupt handling
//
// Called once per instruction, before fetch, except during delay slots.
// Mirrors arcompact_device::check_interrupts() from MAME.
//
// Two priority levels:
//   Level 2 (high): enabled when STATUS32.E2 set; uses ILINK2 / STATUS32_L2
//   Level 1 (low):  enabled when STATUS32.E1 set; uses ILINK1 / STATUS32_L1
//
// AUX_IRQ_LEV bitmask determines which IRQ numbers are level 2.
// Vector table: INTVECTORBASE + vector_number * 8.
// ---------------------------------------------------------------------------

void Cpu::check_interrupts()
{
    if (!m_regs.pending_ints)
        return;

    // Priority table from MAME arcompact_execute.cpp check_interrupts():
    // Index = position of highest-priority bit in priority_adjusted_ints
    // (MSB = highest priority after rearrangement).
    // Maps count_leading_zeros(priority_adjusted_ints) → actual vector number.
    static const int RELATIVE_PRIORITY[32] = {
        0x00, 0x01, 0x02, 0x07, 0x06, 0x1f, 0x1e, 0x1d,
        0x1c, 0x1b, 0x1a, 0x19, 0x18, 0x17, 0x16, 0x15,
        0x14, 0x13, 0x12, 0x11, 0x10, 0x0f, 0x0e, 0x0d,
        0x0c, 0x0b, 0x0a, 0x09, 0x08, 0x05, 0x04, 0x03
    };

    // STATUS32 bit 2 = E2 (level-2 enable), bit 1 = E1 (level-1 enable)
    bool level2_enabled = (m_regs.status32 & STATUS32_E2) != 0;
    bool level1_enabled = (m_regs.status32 & STATUS32_E1) != 0;

    uint32_t level2_ints = m_regs.pending_ints &  m_regs.aux_irq_lev;
    uint32_t level1_ints = m_regs.pending_ints & ~m_regs.aux_irq_lev;

    uint32_t level_masked_ints = 0;
    bool     is_level2 = false;

    if (level2_enabled && level2_ints)
    {
        level_masked_ints = level2_ints;
        is_level2 = true;
    }
    else if (level1_enabled && level1_ints)
    {
        level_masked_ints = level1_ints;
        is_level2 = false;
    }
    else
    {
        return; // no enabled pending interrupts
    }

    // MAME priority reordering (from arcompact_execute.cpp):
    // Rearranges the pending bitmask so MSB = highest priority, then
    // count_leading_zeros gives the index into RELATIVE_PRIORITY[].
    //
    // priority_adjusted_ints = (bitswap(level_masked_ints, 0,1,2) << 29)
    //                        | (BIT(level_masked_ints, 6, 2) << 27)
    //                        | (BIT(level_masked_ints, 8, 24) << 3)
    //                        | BIT(level_masked_ints, 3, 3)
    //
    // bitswap(x, 0,1,2): reverses bits 0,1,2 → puts them at bits 2,1,0
    //   = ((x&1)<<2)|((x&2))|((x&4)>>2)  = bits 2,1,0 of x reversed
    // BIT(x, start, len): extract 'len' bits starting at 'start'
    //   = (x >> start) & ((1<<len)-1)
    {
        uint32_t m = level_masked_ints;

        // bitswap(m, 0,1,2) = reverse bits [2:0]
        uint32_t bswap = ((m & 0x1u) << 2) | (m & 0x2u) | ((m & 0x4u) >> 2);

        // BIT(m, 6, 2) = bits [7:6]
        uint32_t b6_2 = (m >> 6) & 0x3u;

        // BIT(m, 8, 24) = bits [31:8]
        uint32_t b8_24 = (m >> 8) & 0xFFFFFFu;

        // BIT(m, 3, 3) = bits [5:3]
        uint32_t b3_3 = (m >> 3) & 0x7u;

        uint32_t priority_adjusted = (bswap  << 29)
                                   | (b6_2   << 27)
                                   | (b8_24  <<  3)
                                   |  b3_3;

        // count_leading_zeros equivalent
        int clz = 32;
        if (priority_adjusted != 0) {
            clz = 0;
            uint32_t tmp = priority_adjusted;
            if (!(tmp & 0xFFFF0000u)) { clz += 16; tmp <<= 16; }
            if (!(tmp & 0xFF000000u)) { clz +=  8; tmp <<=  8; }
            if (!(tmp & 0xF0000000u)) { clz +=  4; tmp <<=  4; }
            if (!(tmp & 0xC0000000u)) { clz +=  2; tmp <<=  2; }
            if (!(tmp & 0x80000000u)) { clz +=  1; }
        }
        if (clz >= 32) return; // no bit set (shouldn't happen)

        int vector = RELATIVE_PRIORITY[clz];

        // Report the dispatch BEFORE pc is overwritten below — this is the
        // address execution was interrupted at (same value saved to
        // ILINK1/ILINK2), matching MAME's -debuglog "[interrupted at ...]"
        // annotation.
        if (m_irqTraceFn)
            m_irqTraceFn(m_irqTraceCtx, m_regs.pc, vector);

        // IRQ Handling Settings — independent of tracing. If armed for this
        // vector (or for all vectors) it may request an immediate pause;
        // see the m_irqPauseFired check in step() for how that's honored.
        if (m_irqWatchFn) {
            if (m_irqWatchFn(m_irqWatchCtx, m_regs.pc, vector))
                m_irqPauseFired = true;
        }

        // Save context and mask STATUS32
        if (is_level2)
        {
            m_regs.regs[REG_ILINK2] = m_regs.pc;
            m_regs.status32_l2      = m_regs.status32;
            m_regs.status32        &= 0xFFFFFFF9u; // clear E1+E2 (bits 1,2)
            m_regs.aux_irq_lv12    |= 0x02u;
        }
        else
        {
            m_regs.regs[REG_ILINK1] = m_regs.pc;
            m_regs.status32_l1      = m_regs.status32;
            m_regs.status32        &= 0xFFFFFFFDu; // clear E1 only (bit 1)
            m_regs.aux_irq_lv12    |= 0x01u;
        }

        m_regs.pending_ints     &= ~(1u << vector);
        set_pc(m_regs.intvectorbase + static_cast<uint32_t>(vector) * 8u);
        m_regs.allow_loop_check  = false;
        clear_sleep();
    }
}

// ---------------------------------------------------------------------------
// step() — main emulation entry point.
//
// Matches the execute_run() loop in MAME arcompact_execute.cpp, adapted for
// a single-step model (EmulatorCore calls this in a tight loop).
//
// Returns the number of clock cycles consumed (used by EmulatorCore for
// frame-rate pacing).  We return a fixed 5 cycles per instruction to match
// MAME's execute_min/max_cycles = 5.  Adjust later if needed.
// ---------------------------------------------------------------------------

int Cpu::step()
{
    // --- Trace callback — fires BEFORE execution on every instruction,
    // including delay slot instructions (MAME traces them too).
    if (m_traceFn)
        m_traceFn(m_traceCtx, m_regs.pc);

    // --- Interrupt check (skipped during delay slot, matching MAME) ---
    if (!m_regs.delay_active) {
        check_interrupts();

        // If IRQ Handling Settings requested a pause, stop right here —
        // do NOT fetch/execute this cycle. PC already points at the ISR's
        // vector-table entry (set by check_interrupts() above), so this
        // lands the pause exactly at the ISR's first instruction with zero
        // ISR instructions executed. m_irqPauseFired stays set for
        // EmulatorCore to observe via takeIrqPauseFlag() right after this
        // step() call returns.
        if (m_irqPauseFired)
            return 5;
    }

    // --- Sleep / halt ---
    if (is_sleeping())
        return 5; // halted — burn cycles without executing

    // --- Fetch first halfword ---
    uint16_t op16 = READ16(m_regs.pc);

    /* // --- Delay slot handling ---
    if (m_regs.delay_active)
    {
        // Execute the one instruction sitting in the delay slot
        uint32_t next_pc = get_instruction(op16);
        // If this was a branch-and-link, record BLINK as the instruction
        // AFTER the delay slot (i.e. after the instruction that set up the
        // delay slot, which is already next_pc here after get_instruction
        // advanced past the delay-slot instruction word).
        if (m_regs.delay_link)
            m_regs.regs[REG_BLINK] = next_pc;

        // Now actually jump
        set_pc(m_regs.delay_jump);

        m_regs.delay_active     = false;
        m_regs.delay_link       = false;
        m_regs.allow_loop_check = false;
    }
    else
    {
        // --- Normal execution ---
        uint32_t next_pc = get_instruction(op16);
        set_pc(next_pc);

        // --- Hardware loop check ---
        // Suppressed for one cycle after any branch/jump/IRQ.
        if (m_regs.allow_loop_check)
        {
            if (m_regs.pc == m_regs.lp_end)
            {
                // LP_COUNT != 1 means we loop back; LP_COUNT == 1 means fall through
                if (m_regs.regs[REG_LP_COUNT] != 1u)
                    set_pc(m_regs.lp_start);
                m_regs.regs[REG_LP_COUNT]--;
            }
        }
        else
        {
            m_regs.allow_loop_check = true;
        }
    } */
	if (m_regs.delay_active)
	{
		uint32_t next_pc = get_instruction(op16);
		if (m_regs.delay_link)
			m_regs.regs[REG_BLINK] = next_pc;
		set_pc(m_regs.delay_jump);
		m_regs.delay_active = false;
		m_regs.delay_link = false;
		m_regs.allow_loop_check = false;
	}
	else
	{
		uint32_t next_pc = get_instruction(op16);
		set_pc(next_pc);
	}
	
	// --- Hardware loop check --- (now runs every cycle, matching MAME)
	if (m_regs.allow_loop_check)
	{
		if (m_regs.pc == m_regs.lp_end)
		{
			if (m_regs.regs[REG_LP_COUNT] != 1u)
				set_pc(m_regs.lp_start);
			m_regs.regs[REG_LP_COUNT]--;
		}
	}
	else
	{
		m_regs.allow_loop_check = true;
	}

    return 5; // fixed ARCompact pipeline depth (see MAME execute_min_cycles)
}

// ---------------------------------------------------------------------------
// get_instruction() — top-level fetch/decode dispatch.
//
// Argument: the first 16-bit halfword already fetched from m_regs.pc.
// Returns: the new PC value after this instruction (branch target or pc+N).
//
// Decode rule (ARCompact spec):
//   bits [15:11] of the first halfword < 0x0C  →  32-bit instruction
//   bits [15:11] >= 0x0C                        →  16-bit instruction
//
// For 32-bit: fetch the second halfword from pc+2, assemble into a 32-bit
// word (first halfword is the HIGH 16 bits of the encoding), then dispatch.
// ---------------------------------------------------------------------------

uint32_t Cpu::get_instruction(uint16_t op16)
{
    uint8_t grp = static_cast<uint8_t>((op16 >> 11) & 0x1Fu);

    if (grp < 0x0Cu)
    {
        // ---- 32-bit instruction ----
        // Assemble full 32-bit opcode: first halfword is bits [31:16]
        uint32_t op = (static_cast<uint32_t>(op16) << 16)
                    | static_cast<uint32_t>(READ16(m_regs.pc + 2));

        switch (grp)
        {
        case 0x00: // Bcc — Branch conditional / unconditional
        {
            uint8_t sub = static_cast<uint8_t>((op >> 16) & 0x01u);
            if (sub == 0x00) return handleop32_B_cc_D_s21(op);
            else             return handleop32_B_D_s25(op);
        }

        case 0x01: // BL / BR — Branch & Link / Branch on Compare
        {
            uint8_t sub = static_cast<uint8_t>((op >> 16) & 0x01u);
            if (sub == 0x00)
            {
                // BL or BLcc
                uint8_t sub2 = static_cast<uint8_t>((op >> 17) & 0x01u);
                if (sub2 == 0x00) return handleop32_BL_cc_d_s21(op);
                else              return handleop32_BL_d_s25(op);
            }
            else
            {
                // BRcc — branch on compare (reg-reg or reg-imm)
                // Condition is in bits [3:0] (4-bit field).
                // MAME maps: 0x00–0x05 → cond 0–5 (BREQ/BRNE/BRLT/BRGE/BRLO/BRHS)
                //            0x0E      → cond 6 (BBIT0)
                //            0x0F      → cond 7 (BBIT1)
                uint8_t raw4     = static_cast<uint8_t>(op & 0x0Fu);
                uint8_t imm_flag = static_cast<uint8_t>((op >> 4) & 0x01u);
                uint8_t cond;
                if      (raw4 <= 0x05u) cond = raw4;
                else if (raw4 == 0x0Eu) cond = 6;
                else if (raw4 == 0x0Fu) cond = 7;
                else                    cond = raw4; // reserved
                if (imm_flag == 0) return handleop32_BRxx_reg_reg(op, cond);
                else               return handleop32_BRxx_reg_imm(op, cond);
            }
        }

        case 0x02: return handleop32_LD_r_o(op);   // LD [b+s9]
        case 0x03: return handleop32_ST_r_o(op);   // ST [b+s9]
        case 0x04: return handleop32_general_alu(op); // Main ALU group
        case 0x05: return handleop32_ext05(op);       // DSP/extended

        case 0x06:
        case 0x07:
        case 0x08:
        case 0x09:
        case 0x0A:
        case 0x0B:
            return handleop32_ext_unimpl(op, grp); // extension slots

        default:
            // Should not reach (grp < 0x0C covered all cases above)
            if (m_faultFn)
                m_faultFn(m_faultCtx, m_regs.pc, op, /*isIllegal=*/true);
            return m_regs.pc + 4;
        }
    }
    else
    {
        // ---- 16-bit instruction ----
        return dispatch16(op16, grp);
    }
}

// ---------------------------------------------------------------------------
// 32-bit opcode group 0x04 dispatcher
//
// This is the largest group: ALU ops, shifts, jumps, aux access, loop setup,
// and single-operand ops.  Sub-opcode is in bits [21:16] of the full 32-bit
// encoding.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// handleop32_general_alu — group 0x04 dispatcher and ALU implementations.
//
// --- HOW 32-BIT OPERAND DECODING WORKS ---
//
// Every group-0x04 instruction is 32 bits assembled as:
//   [31:27] major opcode = 0x04  (always for this group)
//   [26:24] breg bits [5:3]      (high 3 of the 6-bit register index)
//   [23:22] p field              (selects operand format — see below)
//   [21:16] sub-opcode           (which ALU op: ADD, SUB, AND, etc.)
//   [15]    F flag               (1 = update condition flags)
//   [14:12] breg bits [2:0]      (low 3 of breg — NOTE: breg is SPLIT)
//   [11:6]  creg OR u6 imm       (source 2 register index, or 6-bit unsigned imm)
//   [5:0]   areg OR s12 low bits (destination register, or low 6 of signed 12-bit imm)
//
// breg reconstruction: ((op>>24)&7) | (((op>>12)&7)<<3)  — see f32_breg()
// creg: (op>>6)&0x3F                                       — see f32_creg()
// areg: op&0x3F                                            — see f32_areg()
//
// The p field (bits [23:22]) picks the source-2 operand and writeback target:
//
//   p=0x00  reg/reg  →  a = b OP c         (areg is dest, creg is src2)
//   p=0x01  reg/u6   →  a = b OP u6        (areg is dest, u6 is src2)
//   p=0x02  reg/s12  →  b = b OP s12       (breg is both src1 and dest)
//   p=0x03  conditional form:
//             bit5=0  b = b OP c   if cc    (breg is dest)
//             bit5=1  b = b OP u6  if cc    (breg is dest)
//
// LIMM (long immediate): if breg or creg == 0x3E (REG_LIMM), the next
// 4 bytes after the instruction are a 32-bit constant loaded into
// regs[REG_LIMM].  check_limm() handles this and returns 8 instead of 4.
//
// The ALU_OP macro below handles all four p-modes for a given operation,
// keeping the per-opcode cases tiny.  For ops that don't write back a
// result (CMP, TST), use ALU_OP_NOWRITE instead.
// ---------------------------------------------------------------------------

// Expand a full ALU op across all four p-modes.
// op_expr: expression using variables `bval` and `src2`, produces `result`.
// flag_call: function call to update flags, using result/bval/src2.
#define ALU_OP(op_expr, flag_call)                                          \
{                                                                            \
    uint8_t b = f32_breg(op), c = f32_creg(op), a = f32_areg(op);          \
    uint8_t p = f32_p(op);                                                  \
    bool    F = f32_F(op);                                                   \
    switch (p) {                                                             \
    case 0x00: { /* a = b OP c */                                            \
        int size = check_limm(b, c);                                         \
        uint32_t bval = m_regs.regs[b], src2 = m_regs.regs[c];              \
        uint32_t result = (op_expr);                                         \
        if (F) { flag_call; }                                                \
        m_regs.regs[a] = result;                                             \
        return m_regs.pc + size; }                                           \
    case 0x01: { /* a = b OP u6 */                                           \
        int size = check_limm(b);                                            \
        uint32_t bval = m_regs.regs[b], src2 = f32_u6(op);                  \
        uint32_t result = (op_expr);                                         \
        if (F) { flag_call; }                                                \
        m_regs.regs[a] = result;                                             \
        return m_regs.pc + size; }                                           \
    case 0x02: { /* b = b OP s12 */                                          \
        int size = check_limm(b);                                            \
        uint32_t bval = m_regs.regs[b];                                      \
        uint32_t src2 = static_cast<uint32_t>(f32_s12(op));                 \
        uint32_t result = (op_expr);                                         \
        if (F) { flag_call; }                                                \
        m_regs.regs[b] = result;                                             \
        return m_regs.pc + size; }                                           \
    case 0x03: {                                                             \
        bool imm_mode = (op >> 5) & 1;                                       \
        uint8_t cc = f32_condition(op);                                      \
        if (imm_mode) { /* b = b OP u6, conditional */                       \
            int size = check_limm(b);                                        \
            if (check_condition(cc)) {                                       \
                uint32_t bval = m_regs.regs[b], src2 = f32_u6(op);          \
                uint32_t result = (op_expr);                                 \
                if (F) { flag_call; }                                        \
                m_regs.regs[b] = result;                                     \
            }                                                                \
            return m_regs.pc + size;                                         \
        } else { /* b = b OP c, conditional */                               \
            int size = check_limm(b, c);                                     \
            if (check_condition(cc)) {                                       \
                uint32_t bval = m_regs.regs[b], src2 = m_regs.regs[c];      \
                uint32_t result = (op_expr);                                 \
                if (F) { flag_call; }                                        \
                m_regs.regs[b] = result;                                     \
            }                                                                \
            return m_regs.pc + size;                                         \
        } }                                                                  \
    }                                                                        \
    return m_regs.pc + 4;                                                    \
}

// Variant for CMP/TST/RCMP: always sets flags, never writes back a result.
#define ALU_OP_NOWRITE(op_expr, flag_call)                                   \
{                                                                            \
    uint8_t b = f32_breg(op), c = f32_creg(op);                             \
    uint8_t p = f32_p(op);                                                   \
    switch (p) {                                                             \
    case 0x00: { int size = check_limm(b, c);                                \
        uint32_t bval = m_regs.regs[b], src2 = m_regs.regs[c];              \
        uint32_t result = (op_expr); flag_call;                              \
        return m_regs.pc + size; }                                           \
    case 0x01: { int size = check_limm(b);                                   \
        uint32_t bval = m_regs.regs[b], src2 = f32_u6(op);                  \
        uint32_t result = (op_expr); flag_call;                              \
        return m_regs.pc + size; }                                           \
    case 0x02: { int size = check_limm(b);                                   \
        uint32_t bval = m_regs.regs[b];                                      \
        uint32_t src2 = static_cast<uint32_t>(f32_s12(op));                 \
        uint32_t result = (op_expr); flag_call;                              \
        return m_regs.pc + size; }                                           \
    case 0x03: {                                                             \
        bool imm_mode = (op >> 5) & 1;                                       \
        uint8_t cc = f32_condition(op);                                      \
        if (imm_mode) { int size = check_limm(b);                            \
            if (check_condition(cc)) {                                       \
                uint32_t bval = m_regs.regs[b], src2 = f32_u6(op);          \
                uint32_t result = (op_expr); flag_call; }                    \
            return m_regs.pc + size; }                                       \
        else { int size = check_limm(b, c);                                  \
            if (check_condition(cc)) {                                       \
                uint32_t bval = m_regs.regs[b], src2 = m_regs.regs[c];      \
                uint32_t result = (op_expr); flag_call; }                    \
            return m_regs.pc + size; } }                                     \
    }                                                                        \
    return m_regs.pc + 4;                                                    \
}

// Single-operand (SOP) pattern: b = OP c  (p=0 only, from creg; p=1 from u6)
#define SOP_OP(op_expr, flag_call)                                           \
{                                                                            \
    uint8_t b = f32_breg(op), c = f32_creg(op);                             \
    uint8_t p = f32_p(op); bool F = f32_F(op);                              \
    if (p == 0x00) {                                                         \
        int size = check_limm(c);                                            \
        uint32_t src = m_regs.regs[c];                                       \
        uint32_t result = (op_expr); if (F) { flag_call; }                   \
        m_regs.regs[b] = result; return m_regs.pc + size; }                 \
    else if (p == 0x01) {                                                    \
        uint32_t src = f32_u6(op);                                           \
        uint32_t result = (op_expr); if (F) { flag_call; }                   \
        m_regs.regs[b] = result; return m_regs.pc + 4; }                    \
    return m_regs.pc + 4;                                                    \
}

uint32_t Cpu::handleop32_general_alu(uint32_t op)
{
    uint8_t sub = static_cast<uint8_t>((op >> 16) & 0x3Fu);

    switch (sub)
    {
    // -----------------------------------------------------------------------
    // Two-source ALU ops — all use ALU_OP macro
    // -----------------------------------------------------------------------

    // ADD<.f> a,b,c   0010 0bbb 0000 0000  FBBB CCCC CCAA AAAA
    // ADD<.f> a,b,u6  0010 0bbb 0100 0000  FBBB uuuu uuAA AAAA
    // ADD<.f> b,b,s12 0010 0bbb 1000 0000  FBBB ssss ssSS SSSS
    // ADD<cc><.f> b,b,c/u6  p=3
    case 0x00: ALU_OP(bval + src2, flags_add(result, bval, src2))

    // ADC — add with carry
    case 0x01: ALU_OP(bval + src2 + (flag_C() ? 1u : 0u),
                      flags_add(result, bval, src2 + (flag_C() ? 1u : 0u)))

    // SUB<.f> a,b,c
    case 0x02: ALU_OP(bval - src2, flags_sub(result, bval, src2))

    // SBC — subtract with borrow
    case 0x03: ALU_OP(bval - src2 - (flag_C() ? 1u : 0u),
                      flags_sub(result, bval, src2 + (flag_C() ? 1u : 0u)))

    // AND<.f>
    case 0x04: ALU_OP(bval & src2, flags_nz(result))

    // OR<.f>
    case 0x05: ALU_OP(bval | src2, flags_nz(result))

    // BIC<.f> — AND NOT
    case 0x06: ALU_OP(bval & (~src2), flags_nz(result))

    // XOR<.f>
    case 0x07: ALU_OP(bval ^ src2, flags_nz(result))

    // MAX<.f> — signed maximum
    case 0x08: ALU_OP((static_cast<int32_t>(bval) >= static_cast<int32_t>(src2)) ? bval : src2,
                      flags_nz(result))

    // MIN<.f> — signed minimum
    case 0x09: ALU_OP((static_cast<int32_t>(bval) <= static_cast<int32_t>(src2)) ? bval : src2,
                      flags_nz(result))

    // MOV
    case 0x0A: return handleop32_MOV(op);

    // TST — AND, no writeback, always sets flags
    case 0x0B: ALU_OP_NOWRITE(bval & src2, flags_nz(result))

    // CMP — SUB, no writeback, always sets flags
    case 0x0C: ALU_OP_NOWRITE(bval - src2, flags_sub(result, bval, src2))

    // RCMP — reverse CMP (src2 - b)
    case 0x0D: ALU_OP_NOWRITE(src2 - bval, flags_sub(result, src2, bval))

    // RSUB — reverse subtract (src2 - b → a)
    case 0x0E: ALU_OP(src2 - bval, flags_sub(result, src2, bval))

    // BSET — set bit
    case 0x0F: ALU_OP(bval | (1u << (src2 & 31u)), flags_nz(result))

    // BCLR — clear bit
    case 0x10: ALU_OP(bval & ~(1u << (src2 & 31u)), flags_nz(result))

    // BTST — bit test, no writeback
    case 0x11: ALU_OP_NOWRITE((bval >> (src2 & 31u)) & 1u, flags_nz(result))

    // BXOR — flip bit
    case 0x12: ALU_OP(bval ^ (1u << (src2 & 31u)), flags_nz(result))

    // BMSK — mask from bit 0 to bit N-1
    case 0x13: ALU_OP(bval & ((1u << (src2 + 1u)) - 1u), flags_nz(result))

    // ADD1 — b + (c << 1)
    case 0x14: ALU_OP(bval + (src2 << 1), flags_add(result, bval, src2 << 1))

    // ADD2 — b + (c << 2)
    case 0x15: ALU_OP(bval + (src2 << 2), flags_add(result, bval, src2 << 2))

    // ADD3 — b + (c << 3)
    case 0x16: ALU_OP(bval + (src2 << 3), flags_add(result, bval, src2 << 3))

    // SUB1 — b - (c << 1)
    case 0x17: ALU_OP(bval - (src2 << 1), flags_sub(result, bval, src2 << 1))

    // SUB2 — b - (c << 2)
    case 0x18: ALU_OP(bval - (src2 << 2), flags_sub(result, bval, src2 << 2))

    // SUB3 — b - (c << 3)
    case 0x19: ALU_OP(bval - (src2 << 3), flags_sub(result, bval, src2 << 3))

    // MPY — signed 32×32, low 32 bits  (also sets MLO/MMID/MHI)
    case 0x1A:
    {
        uint8_t b = f32_breg(op), c = f32_creg(op), a = f32_areg(op);
        int size = check_limm(b, c);
        int64_t full = static_cast<int64_t>(static_cast<int32_t>(m_regs.regs[b]))
                     * static_cast<int64_t>(static_cast<int32_t>(m_regs.regs[c]));
        uint32_t lo = static_cast<uint32_t>(full);
        m_regs.regs[REG_MLO]  = lo;
        m_regs.regs[REG_MMID] = lo; // hardware quirk: MMID = MLO (see MAME comment)
        m_regs.regs[REG_MHI]  = static_cast<uint32_t>(full >> 32);
        if (f32_F(op)) flags_nz(lo);
        m_regs.regs[a] = lo;
        return m_regs.pc + size;
    }

    // MPYH — signed 32×32, high 32 bits
    case 0x1B:
    {
        uint8_t b = f32_breg(op), c = f32_creg(op), a = f32_areg(op);
        int size = check_limm(b, c);
        int64_t full = static_cast<int64_t>(static_cast<int32_t>(m_regs.regs[b]))
                     * static_cast<int64_t>(static_cast<int32_t>(m_regs.regs[c]));
        uint32_t hi = static_cast<uint32_t>(full >> 32);
        if (f32_F(op)) flags_nz(hi);
        m_regs.regs[a] = hi;
        return m_regs.pc + size;
    }

    // MPYHU — unsigned 32×32, high 32 bits
    case 0x1C:
    {
        uint8_t b = f32_breg(op), c = f32_creg(op), a = f32_areg(op);
        int size = check_limm(b, c);
        uint64_t full = static_cast<uint64_t>(m_regs.regs[b])
                      * static_cast<uint64_t>(m_regs.regs[c]);
        uint32_t hi = static_cast<uint32_t>(full >> 32);
        if (f32_F(op)) flags_nz(hi);
        m_regs.regs[a] = hi;
        return m_regs.pc + size;
    }

    // MPYU — unsigned 32×32, low 32 bits
    case 0x1D:
    {
        uint8_t b = f32_breg(op), c = f32_creg(op), a = f32_areg(op);
        int size = check_limm(b, c);
        uint64_t full = static_cast<uint64_t>(m_regs.regs[b])
                      * static_cast<uint64_t>(m_regs.regs[c]);
        uint32_t lo = static_cast<uint32_t>(full);
        if (f32_F(op)) flags_nz(lo);
        m_regs.regs[a] = lo;
        return m_regs.pc + size;
    }

    // -----------------------------------------------------------------------
    // Jump group  (sub 0x20–0x23)
    //
    // J / JL use the same p-field operand modes as ALU ops, but the source
    // value is used as the jump target rather than an ALU operand.
    //
    // J [c]     p=0x00, delay=0, link=0
    // J.D [c]   p=0x00, delay=1, link=0
    // JL [c]    p=0x00, delay=0, link=1
    // JL.D [c]  p=0x00, delay=1, link=1
    //
    // When p=0x03 (conditional), the condition is in bits [4:0].
    // The F flag (bit 15) is used for jumping to ILINK1/ILINK2 (restores STATUS32).
    // -----------------------------------------------------------------------
    case 0x20: // J   no delay, no link
    case 0x21: // J.D delay slot
    case 0x22: // JL  no delay, link
    case 0x23: // JL.D delay + link
    {
        bool delay = (sub & 1) != 0;
        bool link  = (sub & 2) != 0;
        uint8_t p  = f32_p(op);
        bool    F  = f32_F(op);

        if (p == 0x03)
        {
            // Conditional form: check cc before jumping
            bool imm_mode = (op >> 5) & 1;
            uint8_t cc = f32_condition(op);
            if (imm_mode)
            {
                // J<cc> u6 — jump to u6 value (unusual but spec-legal)
                int size = 4;
                if (check_condition(cc))
                    return handle_jump_to_addr(delay, link, f32_u6(op), m_regs.pc + size);
                return m_regs.pc + size;
            }
            else
            {
                // J<cc> [c]
                uint8_t c = f32_creg(op);
                int size = check_limm(c);
                if (check_condition(cc))
                    return handle_jump_to_register(delay, link, c, m_regs.pc + size, F ? 1 : 0);
                return m_regs.pc + size;
            }
        }
        else if (p == 0x00)
        {
            // J [c]
            uint8_t c = f32_creg(op);
            int size = check_limm(c);
            return handle_jump_to_register(delay, link, c, m_regs.pc + size, F ? 1 : 0);
        }
        else if (p == 0x01)
        {
            // J u6 (immediate target)
            return handle_jump_to_addr(delay, link, f32_u6(op), m_regs.pc + 4);
        }
        else // p == 0x02
        {
            // J s12 (signed immediate target)
            return handle_jump_to_addr(delay, link,
                static_cast<uint32_t>(f32_s12(op)), m_regs.pc + 4);
        }
    }

    // ---- LP — hardware loop setup ----
    case 0x28: return handleop32_LP(op);

    // ---- FLAG — write STATUS32 ----
    case 0x29: return handleop32_FLAG(op);

    // ---- LR / SR — auxiliary register load/store ----
    case 0x2A: return handleop32_LR(op);
    case 0x2B: return handleop32_SR(op);

    // -----------------------------------------------------------------------
    // Single-operand group (sub 0x2F)
    //
    // Layout: [21:16]=0x2F, [15]=F, [14:12]=breg[2:0], [11:6]=creg,
    //         [26:24]=breg[5:3], [5:0]=sop sub-opcode
    //
    // For p=0: b = OP(c)
    // For p=1: b = OP(u6)
    // -----------------------------------------------------------------------
    case 0x2F:
    {
        uint8_t sop = static_cast<uint8_t>(op & 0x3Fu);
        switch (sop)
        {
        // ASL single — shift left by 1 (arithmetic == logical for left)
        // carry = old bit31; V set when sign bit changes
        case 0x00:
        {
            uint8_t b = f32_breg(op), c = f32_creg(op);
            uint8_t p = f32_p(op); bool F = f32_F(op);
            uint32_t src = (p == 0x01) ? f32_u6(op) : m_regs.regs[c];
            int size = (p == 0x00) ? check_limm(c) : 4;
            uint32_t result = src << 1;
            if (F) {
                if (src & 0x80000000u) flag_set_C(); else flag_clr_C();
                if ((src & 0x80000000u) != (result & 0x80000000u)) flag_set_V(); else flag_clr_V();
                flags_nz(result);
            }
            m_regs.regs[b] = result;
            return m_regs.pc + size;
        }
        // ASR single — arithmetic shift right by 1
        case 0x01:
        {
            uint8_t b = f32_breg(op), c = f32_creg(op);
            uint8_t p = f32_p(op); bool F = f32_F(op);
            uint32_t src = (p == 0x01) ? f32_u6(op) : m_regs.regs[c];
            int size = (p == 0x00) ? check_limm(c) : 4;
            uint32_t result = (src >> 1) | (src & 0x80000000u);
            if (F) { if (src & 1u) flag_set_C(); else flag_clr_C(); flags_nz(result); }
            m_regs.regs[b] = result;
            return m_regs.pc + size;
        }
        // LSR single — logical shift right by 1
        case 0x02:
        {
            uint8_t b = f32_breg(op), c = f32_creg(op);
            uint8_t p = f32_p(op); bool F = f32_F(op);
            uint32_t src = (p == 0x01) ? f32_u6(op) : m_regs.regs[c];
            int size = (p == 0x00) ? check_limm(c) : 4;
            uint32_t result = src >> 1;
            if (F) { if (src & 1u) flag_set_C(); else flag_clr_C(); flags_nz(result); }
            m_regs.regs[b] = result;
            return m_regs.pc + size;
        }
        // ROR — true rotate right (bit 0 wraps to bit 31; no carry involvement)
        case 0x03:
        {
            uint8_t b = f32_breg(op), c = f32_creg(op);
            uint8_t p = f32_p(op); bool F = f32_F(op);
            uint32_t src = (p == 0x01) ? f32_u6(op) : m_regs.regs[c];
            int size = (p == 0x00) ? check_limm(c) : 4;
            uint32_t result = (src >> 1) | ((src & 1u) ? 0x80000000u : 0u);
            if (F) { if (src & 1u) flag_set_C(); else flag_clr_C(); flags_nz(result); }
            m_regs.regs[b] = result;
            return m_regs.pc + size;
        }
        // RRC — rotate right through carry (alias in ARCompact, same as ROR)
        case 0x04: SOP_OP((src >> 1) | (flag_C() ? 0x80000000u : 0u), flags_nz(result))

        // SEXB — sign-extend byte
        case 0x05: SOP_OP(static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(src & 0xFFu))), flags_nz(result))

        // SEXW — sign-extend word
        case 0x06: SOP_OP(static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(src & 0xFFFFu))), flags_nz(result))

        // EXTB — zero-extend byte
        case 0x07: SOP_OP(src & 0xFFu, flags_nz(result))

        // EXTW — zero-extend word
        case 0x08: SOP_OP(src & 0xFFFFu, flags_nz(result))

        // ABS — absolute value
        // Flags (when F): Z=result==0, N=src==INT_MIN, C=src was negative, V=src==INT_MIN
        case 0x09:
        {
            uint8_t b = f32_breg(op), c = f32_creg(op);
            uint8_t p = f32_p(op); bool F = f32_F(op);
            uint32_t src = (p == 0x01) ? f32_u6(op) : m_regs.regs[c];
            int size = (p == 0x00) ? check_limm(c) : 4;
            uint32_t result = (src & 0x80000000u)
                              ? (0x80000000u - (src & 0x7FFFFFFFu))
                              : src;
            if (F) {
                if (result == 0u)          flag_set_Z(); else flag_clr_Z();
                if (src == 0x80000000u)    flag_set_N(); else flag_clr_N();
                if (src & 0x80000000u)     flag_set_C(); else flag_clr_C();
                if (src == 0x80000000u)    flag_set_V(); else flag_clr_V();
            }
            m_regs.regs[b] = result;
            return m_regs.pc + size;
        }

        // NOT — bitwise complement
        case 0x0A: SOP_OP(~src, flags_nz(result))

        // RLC — rotate left through carry
        case 0x0B:
        {
            uint8_t b = f32_breg(op), c = f32_creg(op);
            uint8_t p = f32_p(op); bool F = f32_F(op);
            uint32_t src = (p == 0x01) ? f32_u6(op) : m_regs.regs[c];
            int size = (p == 0x00) ? check_limm(c) : 4;
            uint32_t result = (src << 1) | (flag_C() ? 1u : 0u);
            if (F) { if (src & 0x80000000u) flag_set_C(); else flag_clr_C(); flags_nz(result); }
            m_regs.regs[b] = result;
            return m_regs.pc + size;
        }

        // EX — atomic exchange: swap reg and memory location
        case 0x16: return handleop32_EX(op);

        // ZOP — zero-operand group: SLEEP/SWI/SYNC/RTIE/BRK
        // Field: [11:6] = zop sub-opcode (same as creg position)
        case 0x3F:
        {
            uint8_t zop = static_cast<uint8_t>((op >> 6) & 0x3Fu);
            switch (zop)
            {
            case 0x01: return handleop32_SLEEP(op);
            case 0x02: return handleop32_SWI(op);
            case 0x03: return handleop32_SYNC(op);
            case 0x04: return handleop32_RTIE(op);
            case 0x05: return handleop32_BRK(op);
            default:   return m_regs.pc + 4;
            }
        }
        default:
            return m_regs.pc + 4;
        }
    }

    // -----------------------------------------------------------------------
    // LDrr group (sub 0x30–0x37)
    //
    // LD a,[b,c]  — load from address (regs[b] + regs[c])
    // Encoding:  [5:0]=areg, [11:6]=creg, breg split as usual
    //
    // The Z and X fields are embedded in the sub-opcode bits themselves
    // (matching MAME arcompact.cpp: handleop32_LDrr(op, (op>>17)&3, (op>>16)&1))
    // where bit[16] = X (sign extend), bits[18:17] = Z (data size).
    // Sub-opcode bits [2:0] = {Z[1], Z[0], X}, so:
    //   0x30 (0b110000): Z=0, X=0  → word,  no sign-extend
    //   0x31 (0b110001): Z=0, X=1  → word.X (illegal per spec but pass through)
    //   0x32 (0b110010): Z=1, X=0  → byte,  zero-extend
    //   0x33 (0b110011): Z=1, X=1  → byte,  sign-extend
    //   0x34 (0b110100): Z=2, X=0  → hword, zero-extend
    //   0x35 (0b110101): Z=2, X=1  → hword, sign-extend
    //
    // Pass dataSize as MAME Z values (0=word, 1=byte, 2=hword) so the
    // handler matches MAME's arcompact_handle_ld_helper exactly.
    // -----------------------------------------------------------------------
    case 0x30: return handleop32_LDrr(op, 0, 0); // LD   word
    case 0x31: return handleop32_LDrr(op, 0, 1); // LD.X word (illegal but handle)
    case 0x32: return handleop32_LDrr(op, 1, 0); // LDB  byte, zero-extend
    case 0x33: return handleop32_LDrr(op, 1, 1); // LDB.X byte, sign-extend
    case 0x34: return handleop32_LDrr(op, 2, 0); // LDW  halfword, zero-extend
    case 0x35: return handleop32_LDrr(op, 2, 1); // LDW.X halfword, sign-extend

    default:
        return m_regs.pc + 4;
    }
}

#undef ALU_OP
#undef ALU_OP_NOWRITE
#undef SOP_OP

// ---------------------------------------------------------------------------
// 32-bit opcode stubs
//
// Each function below has a comment explaining what it should do.
// The TODO markers are the bodies to fill in.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Branch helper — shared by B, BL, BRxx.
//
// `address` is a signed halfword offset (in units of 2 bytes).
// `n` is the delay-slot bit (1 = execute one more instruction first).
// `link` = true for BL (saves return address to BLINK).
// Returns the new PC.
// ---------------------------------------------------------------------------
static inline uint32_t branch_take(uint32_t pc, int32_t halfword_offset,
                                   bool n, bool link,
                                   bool &delay_active, bool &delay_link,
                                   uint32_t &delay_jump,
                                   uint32_t &blink_reg,
                                   bool &allow_loop_check,
                                   int size)
{
    uint32_t target = (pc & 0xFFFFFFFCu) + static_cast<uint32_t>(halfword_offset * 2);
    if (n) {
        delay_active = true;
        delay_jump   = target;
        delay_link   = link;
        // Do NOT set blink here when delay=true — the execute loop sets
        // blink = next_pc after the delay slot instruction runs (matches MAME).
        return pc + static_cast<uint32_t>(size); // execute delay slot next
    } else {
        if (link) blink_reg = pc + static_cast<uint32_t>(size);
        // NOTE: 32-bit branches do NOT clear allow_loop_check — this matches MAME's
        // BRxx_takejump() which returns the target directly without touching
        // m_allow_loop_check.  Only 16-bit branches (via branch_common) clear it.
        // Clearing it here was wrong and could suppress hardware loop re-entry.
        return target;
    }
}

// --- 32-bit branch/compare helpers (sign-extend from N bits) ---
static inline int32_t sext(uint32_t val, int bits)
{
    int32_t shift = 32 - bits;
	return (int32_t)(val << shift) >> shift;
}

// B<cc><.d> s21  —  0000 0sss ssss sss0   SSSS SSSS SSNQ QQQQ
// offset bits: [28:22] → low 7, [15:6] → bits [16:7], total 20 bits sign-extended
uint32_t Cpu::handleop32_B_cc_D_s21(uint32_t op)
{
    if (!check_condition(f32_condition(op)))
        return m_regs.pc + 4;
    uint32_t addr = (op & 0x07fe0000u) >> 17; // bit 0 is always 0
    addr |= ((op & 0x0000ffc0u) >> 6) << 10;
    int32_t offset = sext(addr, 20);
    bool n = (op >> 5) & 1;
    return branch_take(m_regs.pc, offset, n, false,
                       m_regs.delay_active, m_regs.delay_link, m_regs.delay_jump,
                       m_regs.regs[REG_BLINK], m_regs.allow_loop_check, 4);
}

// B<.d> s25  —  0000 0sss ssss sss1   SSSS SSSS SSNR tttt
// MAME: same base as s21 + (op & 0x0000000f) << 20 for 4 extra high bits -> 24-bit offset
uint32_t Cpu::handleop32_B_D_s25(uint32_t op)
{
    uint32_t addr = (op & 0x07fe0000u) >> 17; // bit 0 is always 0
    addr |= ((op & 0x0000ffc0u) >> 6) << 10;
    addr |= (op & 0x0000000fu) << 20;
    int32_t offset = sext(addr, 24);
    //bool n = (op >> 5) & 1;
	bool n = ((op & 0x00000020) >> 5) & 1;
    return branch_take(m_regs.pc, offset, n, false,
                       m_regs.delay_active, m_regs.delay_link, m_regs.delay_jump,
                       m_regs.regs[REG_BLINK], m_regs.allow_loop_check, 4);
}

// BL<cc><.d> s21  —  0000 1sss ssss ss00   SSSS SSSS SSNQ QQQQ
// BL uses same offset layout. bit 0 of result is always 0 (word-aligned call target).
uint32_t Cpu::handleop32_BL_cc_d_s21(uint32_t op)
{
    if (!check_condition(f32_condition(op)))
        return m_regs.pc + 4;
    uint32_t addr = (op & 0x07fc0000u) >> 17; // bit 17 masked out (always 0)
    addr |= ((op & 0x0000ffc0u) >> 6) << 10;
    int32_t offset = sext(addr, 20);
    bool n = (op >> 5) & 1;
    return branch_take(m_regs.pc, offset, n, true,
                       m_regs.delay_active, m_regs.delay_link, m_regs.delay_jump,
                       m_regs.regs[REG_BLINK], m_regs.allow_loop_check, 4);
}

// BL<.d> s25  —  0000 1sss ssss ss10   SSSS SSSS SSNR tttt
uint32_t Cpu::handleop32_BL_d_s25(uint32_t op)
{
    uint32_t addr = (op & 0x07fc0000u) >> 17;
    addr |= ((op & 0x0000ffc0u) >> 6) << 10;
    addr |= (op & 0x0000000fu) << 20;
    int32_t offset = sext(addr, 24);
    bool n = (op >> 5) & 1;
    return branch_take(m_regs.pc, offset, n, true,
                       m_regs.delay_active, m_regs.delay_link, m_regs.delay_jump,
                       m_regs.regs[REG_BLINK], m_regs.allow_loop_check, 4);
}

// BRxx<.d> b,c,s9  —  branch on comparison, reg-reg
// Offset field: [28:22] low 7 bits, [15] = sign, assembled as 8-bit signed
uint32_t Cpu::handleop32_BRxx_reg_reg(uint32_t op, uint8_t cond)
{
    uint8_t b = f32_breg(op), c = f32_creg(op);
    int size = check_limm(b, c);
    uint32_t bv = m_regs.regs[b], cv = m_regs.regs[c];

    // Condition check (from MAME BRxx_condition)
    bool taken = false;
    switch (cond) {
    case 0: taken = (bv == cv);                                        break; // BREQ
    case 1: taken = (bv != cv);                                        break; // BRNE
    case 2: taken = (static_cast<int32_t>(bv) <  static_cast<int32_t>(cv)); break; // BRLT
    case 3: taken = (static_cast<int32_t>(bv) >= static_cast<int32_t>(cv)); break; // BRGE
    case 4: taken = (bv <  cv);                                        break; // BRLO
    case 5: taken = (bv >= cv);                                        break; // BRHS
    case 6: taken = !(bv & (1u << (cv & 31u)));                        break; // BBIT0
    case 7: taken =  (bv & (1u << (cv & 31u))) != 0;                  break; // BBIT1
    }
    if (!taken) return m_regs.pc + size;

    // Offset: bits [28:22] are s[6:0], bit [15] is s[7] → 8-bit signed
    uint32_t raw = (op >> 17) & 0x7Fu;
    raw |= ((op >> 15) & 1u) << 7;
    int32_t offset = sext(raw, 8);
    bool n = (op >> 5) & 1;
    return branch_take(m_regs.pc, offset, n, false,
                       m_regs.delay_active, m_regs.delay_link, m_regs.delay_jump,
                       m_regs.regs[REG_BLINK], m_regs.allow_loop_check, size);
}

// BRxx<.d> b,u6,s9  — branch on comparison, reg-immediate
uint32_t Cpu::handleop32_BRxx_reg_imm(uint32_t op, uint8_t cond)
{
    uint8_t b = f32_breg(op);
    int size = check_limm(b);
    uint32_t bv = m_regs.regs[b];
    uint32_t imm = f32_u6(op);

    bool taken = false;
    switch (cond) {
    case 0: taken = (bv == imm);                                        break;
    case 1: taken = (bv != imm);                                        break;
    case 2: taken = (static_cast<int32_t>(bv) <  static_cast<int32_t>(imm)); break;
    case 3: taken = (static_cast<int32_t>(bv) >= static_cast<int32_t>(imm)); break;
    case 4: taken = (bv <  imm);                                        break;
    case 5: taken = (bv >= imm);                                        break;
    case 6: taken = !(bv & (1u << (imm & 31u)));                        break;
    case 7: taken =  (bv & (1u << (imm & 31u))) != 0;                  break;
    }
    if (!taken) return m_regs.pc + size;

    uint32_t raw = (op >> 17) & 0x7Fu;
    raw |= ((op >> 15) & 1u) << 7;
    int32_t offset = sext(raw, 8);
    bool n = (op >> 5) & 1;
    return branch_take(m_regs.pc, offset, n, false,
                       m_regs.delay_active, m_regs.delay_link, m_regs.delay_jump,
                       m_regs.regs[REG_BLINK], m_regs.allow_loop_check, size);
}

// ---------------------------------------------------------------------------
// LD<zz><.x><.aa><.di> a,[b,s9]
//
// Encoding (32-bit, major=0x02):
//   [31:27] = 0x02
//   [26:24] = breg[5:3]
//   [23:16] = s[7:0]   (low 8 bits of 9-bit signed offset)
//   [15]    = s[8]     (sign bit of offset)
//   [14:12] = breg[2:0]
//   [11]    = D (cache bypass, ignored)
//   [10:9]  = aa (address writeback mode)
//   [8:7]   = Z (data size: 00=word 01=byte 10=halfword)
//   [6]     = X (sign-extend)
//   [5:0]   = areg (destination register)
//
// Writeback modes (aa):
//   0 = no writeback; address = regs[b] + s
//   1 = pre-increment:  regs[b] += s, then address = regs[b]
//   2 = post-increment: address = regs[b], then regs[b] += s
//   3 = scaled:         address = regs[b] + (s << (Z==0?2:Z==2?1:0))
// ---------------------------------------------------------------------------
uint32_t Cpu::handleop32_LD_r_o(uint32_t op)
{
    // Reconstruct 9-bit signed offset: bits [23:16]=low8, bit[15]=bit8
    // uint32_t s_raw = ((op >> 16) & 0xFFu) | (((op >> 15) & 1u) << 8);
    // int32_t  s     = sext(s_raw, 9);
	uint32_t s = (op & 0x00ff0000) >> 16;
	s |= (op & 0x00008000) >> 7;
	s = sext(s, 9);

    uint8_t breg = f32_breg(op);
    uint8_t areg = f32_areg(op);
    // int     X    = (op >> 6) & 1;
    // int     Z    = (op >> 7) & 3;
    // int     aa   = (op >> 9) & 3;
	int X  = (op & 0x00000040) >> 6;  //op &= ~0x00000040;
	int Z  = (op & 0x00000180) >> 7;  //op &= ~0x00000180;
	int aa = (op & 0x00000600) >> 9;  //op &= ~0x00000600;

    int size = check_limm(breg);

    // Pre-increment writeback
    if (aa == 1) m_regs.regs[breg] += static_cast<uint32_t>(s);

    uint32_t address = m_regs.regs[breg];
    if      (aa == 0) address += static_cast<uint32_t>(s);
    else if (aa == 3) {
        if      (Z == 0) address += static_cast<uint32_t>(s) << 2;
        else if (Z == 2) address += static_cast<uint32_t>(s) << 1;
        // Z==1 and Z==3 are illegal for mode 3
    }

    uint32_t data = 0;
    if      (Z == 0) { data = READ32(address); }
    else if (Z == 1) { data = READ8(address);  if (X) data = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(data))); }
    else if (Z == 2) { data = READ16(address); if (X) data = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(data))); }

    m_regs.regs[areg] = data;

    // Post-increment writeback
    if (aa == 2) m_regs.regs[breg] += static_cast<uint32_t>(s);

    // Stack log — 32-bit POP: LD.AB a,[sp,s9] where aa=2, breg=SP
    if (aa == 2 && breg == REG_SP)
        STACK_LOG(false, data, address, m_regs.regs[REG_SP], arcRegName(areg));

    return m_regs.pc + size;
}

// ---------------------------------------------------------------------------
// ST<zz><.aa><.di> c,[b,s9]
//
// Encoding (32-bit, major=0x03):
//   [31:27] = 0x03
//   [26:24] = breg[5:3]
//   [23:16] = s[7:0]
//   [15]    = s[8]
//   [14:12] = breg[2:0]
//   [11:6]  = creg
//   [5]     = D (ignored)
//   [4:3]   = aa
//   [2:1]   = Z (data size: 00=word 01=byte 10=halfword)
//   [0]     = reserved
// ---------------------------------------------------------------------------
uint32_t Cpu::handleop32_ST_r_o(uint32_t op)
{
    // uint32_t s_raw = ((op >> 16) & 0xFFu) | (((op >> 15) & 1u) << 8);
    // int32_t  s     = sext(s_raw, 9);
	uint32_t s = (op & 0x00ff0000) >> 16;
	s |= (op & 0x00008000) >> 7;
	s = sext(s, 9);

    uint8_t breg = f32_breg(op);
    uint8_t creg = f32_creg(op);
    //int     Z    = (op >> 1) & 3;
    //int     aa   = (op >> 3) & 3;
	int Z  = (op & 0x00000006) >> 1;
	int aa = (op & 0x00000018) >> 3;

    int size = check_limm(breg, creg);

    // Pre-increment
    if (aa == 1) m_regs.regs[breg] += static_cast<uint32_t>(s);

    uint32_t address = m_regs.regs[breg];
    if      (aa == 0) address += static_cast<uint32_t>(s);
    else if (aa == 3) {
        if      (Z == 0) address += static_cast<uint32_t>(s) << 2;
        else if (Z == 2) address += static_cast<uint32_t>(s) << 1;
    }

    uint32_t data = m_regs.regs[creg];
    if      (Z == 0) WRITE32(address, data);
    else if (Z == 1) WRITE8 (address, static_cast<uint8_t> (data));
    else if (Z == 2) WRITE16(address, static_cast<uint16_t>(data));

    // Post-increment
    if (aa == 2) m_regs.regs[breg] += static_cast<uint32_t>(s);

    // Stack log — 32-bit PUSH: ST.AW c,[sp,s9] where aa=1, breg=SP
    if (aa == 1 && breg == REG_SP)
        STACK_LOG(true, data, address, m_regs.regs[REG_SP], arcRegName(creg));

    return m_regs.pc + size;
}

// ---------------------------------------------------------------------------
// MOV<.cc><.f> b, src
//
// MOV is a special case: it's sub-opcode 0x0A in group 0x04 but has no
// first source operand.  The "b" field is the destination, and the operand
// format follows the same p-field rules as other ALU ops — src comes from
// creg (p=0), u6 (p=1), s12 (p=2), or conditionally (p=3).
// ---------------------------------------------------------------------------
uint32_t Cpu::handleop32_MOV(uint32_t op)
{
    uint8_t b = f32_breg(op);
    uint8_t c = f32_creg(op);
    uint8_t p = f32_p(op);
    bool    F = f32_F(op);

    switch (p)
    {
    case 0x00: {
        int size = check_limm(c);
        uint32_t val = m_regs.regs[c];
        if (F) flags_nz(val);
        m_regs.regs[b] = val;
        return m_regs.pc + size;
    }
    case 0x01: {
        uint32_t val = f32_u6(op);
        if (F) flags_nz(val);
        m_regs.regs[b] = val;
        return m_regs.pc + 4;
    }
    case 0x02: {
        uint32_t val = static_cast<uint32_t>(f32_s12(op));
        if (F) flags_nz(val);
        m_regs.regs[b] = val;
        return m_regs.pc + 4;
    }
    case 0x03: {
        bool imm = (op >> 5) & 1;
        uint8_t cc = f32_condition(op);
        if (imm) {
            int size = check_limm(b);
            if (check_condition(cc)) {
                uint32_t val = f32_u6(op);
                if (F) flags_nz(val);
                m_regs.regs[b] = val;
            }
            return m_regs.pc + size;
        } else {
            int size = check_limm(b, c);
            if (check_condition(cc)) {
                uint32_t val = m_regs.regs[c];
                if (F) flags_nz(val);
                m_regs.regs[b] = val;
            }
            return m_regs.pc + size;
        }
    }
    }
    return m_regs.pc + 4;
}

// FLAG src — copy src into STATUS32 (enables/disables interrupts etc.)
uint32_t Cpu::handleop32_FLAG(uint32_t op)
{
    uint8_t p = f32_p(op);
    uint8_t c = f32_creg(op);
    uint32_t val = 0;
    int size = 4;
    if      (p == 0x00) { size = check_limm(c); val = m_regs.regs[c]; }
    else if (p == 0x01) { val = f32_u6(op); }
    else if (p == 0x02) { val = static_cast<uint32_t>(f32_s12(op)); }

    // p == 0x03: FLAG<cc> — conditional form; check condition before applying.
    // Matches MAME's case 0x03 inside handleop32_FLAG.
    else if (p == 0x03) {
        bool imm_form = (op >> 5) & 1u;
        if (imm_form) {
            // FLAGcc u6
            if (!check_condition(f32_condition(op)))
                return m_regs.pc + 4;
            val = f32_u6(op);
        } else {
            // FLAGcc [c]
            size = check_limm(c);
            if (!check_condition(f32_condition(op)))
                return m_regs.pc + size;
            val = m_regs.regs[c];
        }
    }

    // FLAG updates only individual flag/enable bits — never overwrites the whole
    // STATUS32 word.  Matches MAME handleop32_FLAG_do_op() exactly.
    //
    // Bit 0 (H) = halt.  In MAME this is a fatalerror; we treat it as a no-op
    // for H=1 rather than crashing, but we must NOT gate the E1/E2/N/Z/C/V
    // updates on H being clear — the BIOS frequently constructs a FLAG operand
    // that has bit 0 incidentally set (e.g. FLAG r0 where r0 = 0x03 to enable
    // both E1 and E2; 0x03 & 1 == 1 so the old outer guard would swallow the
    // entire write and leave interrupts disabled, silently).
    if (val & 0x0002u) m_regs.status32 |=  STATUS32_E1; else m_regs.status32 &= ~STATUS32_E1;
    if (val & 0x0004u) m_regs.status32 |=  STATUS32_E2; else m_regs.status32 &= ~STATUS32_E2;
    // bits [7:3] reserved/ignored per MAME
    if (val & 0x0100u) m_regs.status32 |=  STATUS32_V;  else m_regs.status32 &= ~STATUS32_V;
    if (val & 0x0200u) m_regs.status32 |=  STATUS32_C;  else m_regs.status32 &= ~STATUS32_C;
    if (val & 0x0400u) m_regs.status32 |=  STATUS32_N;  else m_regs.status32 &= ~STATUS32_N;
    if (val & 0x0800u) m_regs.status32 |=  STATUS32_Z;  else m_regs.status32 &= ~STATUS32_Z;
    // Bit 0 (H): deliberately ignored — setting H via FLAG is undefined/halt;
    // we do not propagate it into STATUS32 to avoid locking the CPU.
    return m_regs.pc + size;
}

// EX b,[c/u6] — atomic exchange: swap regs[b] with memory at regs[c] or u6
//
// Matches MAME arcompact_execute_ops_04_2f_sop.cpp handleop32_EX exactly:
//   p=0: address = regs[creg]; LIMM allowed for creg (size 8 if creg==REG_LIMM)
//   p=1: address = u6 immediate
//   p=2/3: illegal (ignored here)
//
// NOTE: breg is the data register being swapped — it is never REG_LIMM.
//       MAME only calls check_limm(creg), not check_limm(breg, creg).
uint32_t Cpu::handleop32_EX(uint32_t op)
{
    uint8_t b = f32_breg(op);
    uint8_t p = f32_p(op);

    if (p == 0x00)
    {
        // EX b,[c]
        uint8_t c = f32_creg(op);
        int size  = check_limm(c);           // only creg can be LIMM
        uint32_t addr = m_regs.regs[c];
        uint32_t tmp  = READ32(addr);
        WRITE32(addr, m_regs.regs[b]);
        m_regs.regs[b] = tmp;
        return m_regs.pc + size;
    }
    else if (p == 0x01)
    {
        // EX b,[u6]
        uint32_t addr = f32_u6(op);
        uint32_t tmp  = READ32(addr);
        WRITE32(addr, m_regs.regs[b]);
        m_regs.regs[b] = tmp;
        return m_regs.pc + 4;
    }
    // p=2/3 illegal — skip
    return m_regs.pc + 4;
}

// LR a,[aux_addr] — load auxiliary register
// Address comes from breg (or LIMM if breg==REG_LIMM)
uint32_t Cpu::handleop32_LR(uint32_t op)
{
    // LR b,[c/u6/s12] — load auxiliary register into breg (NOT areg).
    // Matches MAME arcompact_execute_ops_04_aux.cpp handleop32_LR exactly.
    uint8_t breg = f32_breg(op);
    uint8_t p = f32_p(op);
    switch (p)
    {
    case 0x00: { // LR b,[c]
        uint8_t creg = f32_creg(op);
        int size = (creg == REG_LIMM) ? (get_limm_32bit(), 8) : 4;
        m_regs.regs[breg] = READAUX(m_regs.regs[creg]);
        return m_regs.pc + size;
    }
    case 0x01: { // LR b,[u6]
        m_regs.regs[breg] = READAUX(f32_u6(op));
        return m_regs.pc + 4;
    }
    case 0x02: { // LR b,[s12]
        m_regs.regs[breg] = READAUX(static_cast<uint32_t>(f32_s12(op)));
        return m_regs.pc + 4;
    }
    case 0x03: { // LR<cc> b,[u6]  (conditional form, bit5=1 is u6)
        if ((op >> 5) & 1) {
            uint8_t cc = f32_condition(op);
            if (check_condition(cc))
                m_regs.regs[breg] = READAUX(f32_u6(op));
        }
        return m_regs.pc + 4;
    }
    }
    return m_regs.pc + 4;
}

// SR c,[aux_addr] — store to auxiliary register
// Address comes from breg (or LIMM).  Value comes from creg.
uint32_t Cpu::handleop32_SR(uint32_t op)
{
    // SR b,[c/u6/s12] — store breg value to auxiliary register at address c/u6/s12.
    // Matches MAME arcompact_execute_ops_04_aux.cpp handleop32_SR exactly.
    // Note: VALUE is breg, ADDRESS is creg/u6/s12 — opposite of what you might expect.
    uint8_t breg = f32_breg(op);
    uint8_t p = f32_p(op);
    switch (p)
    {
    case 0x00: { // SR b,[c]  — addr from creg
        uint8_t creg = f32_creg(op);
        int size = check_limm(breg, creg);
        WRITEAUX(m_regs.regs[creg], m_regs.regs[breg]);
        return m_regs.pc + size;
    }
    case 0x01: { // SR b,[u6]  — addr is u6 immediate
        int size = check_limm(breg);
        WRITEAUX(f32_u6(op), m_regs.regs[breg]);
        return m_regs.pc + size;
    }
    case 0x02: { // SR b,[s12]  — addr is s12 immediate
        int size = check_limm(breg);
        WRITEAUX(static_cast<uint32_t>(f32_s12(op)), m_regs.regs[breg]);
        return m_regs.pc + size;
    }
    case 0x03: { // SR<cc> b,[u6]  — conditional
        if ((op >> 5) & 1) {
            int size = check_limm(breg);
            uint8_t cc = f32_condition(op);
            if (check_condition(cc))
                WRITEAUX(f32_u6(op), m_regs.regs[breg]);
            return m_regs.pc + size;
        }
        return m_regs.pc + 4;
    }
    }
    return m_regs.pc + 4;
}

// LP<cc> s13 — set up zero-overhead hardware loop
//
// Encoding: [21:16]=0x28, [4:0]=condition code, [15:6]=offset[9:0] (signed,
// in halfwords, relative to PC+4).
// LP_START = PC + 4 (first instruction of the loop)
// LP_END   = (PC & ~3) + sign_extend(offset, 10) * 2
// If condition is false, load 0 into LP_COUNT so the loop body never runs.
uint32_t Cpu::handleop32_LP(uint32_t op)
{
    // LP — zero-overhead loop setup. Matches MAME arcompact_execute_ops_04_loop.cpp.
    //   p=0x02: LP unconditional, uses s12 offset
    //     LP_START = pc+4,  LP_END = (pc&~3) + s12*2
    //   p=0x03: LP<cc>, uses u6 offset
    //     if !cc: jump past loop end (don't set LP regs)
    //     else:   LP_START = pc+4,  LP_END = (pc&~3) + u6*2
    uint8_t p = f32_p(op);
    if (p == 0x02)
    {
        int32_t S = f32_s12(op);
        m_regs.lp_start = m_regs.pc + 4u;
        m_regs.lp_end   = (m_regs.pc & 0xFFFFFFFCu) + static_cast<uint32_t>(S * 2);
        return m_regs.pc + 4;
    }
    else if (p == 0x03)
    {
        uint32_t u  = f32_u6(op);
        uint8_t  cc = f32_condition(op);
        uint32_t end_addr = (m_regs.pc & 0xFFFFFFFCu) + u * 2u;
        if (!check_condition(cc))
        {
            m_regs.allow_loop_check = false;
            return end_addr;
        }
        m_regs.lp_start = m_regs.pc + 4u;
        m_regs.lp_end   = end_addr;
        return m_regs.pc + 4;
    }
    return m_regs.pc + 4;
}

// LD<size> a,[b,c] — register-register addressed load (group 0x04 sub 0x30–0x37)
//
// address = regs[b] + regs[c]
// Z: 0=word, 1=byte, 2=halfword  (matches MAME arcompact_handle_ld_helper Z field)
// X: 0=zero-extend, 1=sign-extend
//
// The 'a' field also drives the address-mode in MAME (bits [23:22] of the
// assembled op).  For the reg-reg form the displacement is regs[c], so we
// re-use arcompact_handle_ld_helper's logic directly: a-mode = (op>>22)&3.
uint32_t Cpu::handleop32_LDrr(uint32_t op, int Z, int X)
{
    uint8_t areg = f32_areg(op), breg = f32_breg(op), creg = f32_creg(op);
    int size = check_limm(breg, creg);

    // Address-writeback mode from bits [23:22] (same field as ALU p-mode)
    int a = (op >> 22) & 3;

    // Displacement is the value of creg (not a scaled-offset like LD s9)
    int32_t s = static_cast<int32_t>(m_regs.regs[creg]);

    // Pre-increment
    if (a == 1) m_regs.regs[breg] += static_cast<uint32_t>(s);

    uint32_t address = m_regs.regs[breg];
    if (a == 0)
        address += static_cast<uint32_t>(s);
    else if (a == 3) {
        if      (Z == 0) address += static_cast<uint32_t>(s) << 2;
        else if (Z == 2) address += static_cast<uint32_t>(s) << 1;
    }

    uint32_t data = 0;
    if (Z == 0) {
        data = READ32(address);
        // X=1 with Z=0 is illegal per spec; ignore X
    } else if (Z == 1) {
        data = READ8(address);
        if (X) data = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(static_cast<uint8_t>(data))));
    } else if (Z == 2) {
        data = READ16(address);
        if (X) data = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(static_cast<uint16_t>(data))));
    }
    m_regs.regs[areg] = data;

    // Post-increment
    if (a == 2) m_regs.regs[breg] += static_cast<uint32_t>(s);

    return m_regs.pc + size;
}

uint32_t Cpu::handleop32_SLEEP(uint32_t op)
{
    // SLEEP — halt until next interrupt.  Sets the ZZ bit in the debug register.
    // The step() loop checks is_sleeping() and burns cycles without fetching.
    set_sleep();
    (void)op;
    return m_regs.pc + 4;
}

uint32_t Cpu::handleop32_SWI(uint32_t op)
{
    // SWI / TRAP0 — software interrupt.
    // ARCompact raises this as a level-1 interrupt to vector 8 (0x40 offset).
    // Save PC to ILINK1, STATUS32 to STATUS32_L1, disable E1, jump to vector.
    //
    // ILINK1 must point to the SWI instruction itself (m_regs.pc), NOT pc+4.
    // ARCompact spec: "ILINK1 ← PC of the instruction that caused the trap."
    // RTIE from the handler returns to the SWI address; it is the handler's
    // responsibility to advance past it (e.g. RTIE after incrementing ILINK1,
    // or the BIOS simply never returns from SWI).  Saving pc+4 was wrong and
    // would cause RTIE to skip the instruction after SWI.
    (void)op;
    m_regs.regs[REG_ILINK1] = m_regs.pc;   // address of the SWI itself
    m_regs.status32_l1      = m_regs.status32;
    m_regs.status32        &= ~static_cast<uint32_t>(STATUS32_E1);
    m_regs.allow_loop_check = false;
    // Vector 8 = INTVECTORBASE + 8*8 = base + 0x40
    return m_regs.intvectorbase + 0x40u;
}

uint32_t Cpu::handleop32_SYNC(uint32_t op)
{
    // SYNC — pipeline flush / memory barrier.  No-op in an interpreter.
    (void)op;
    return m_regs.pc + 4;
}

uint32_t Cpu::handleop32_RTIE(uint32_t op)
{
    // RTIE — Return from Interrupt/Exception.
    //
    // Which level to return from is tracked by AUX_IRQ_LV12:
    //   bit 1 set → returning from level 2 (use ILINK2 / STATUS32_L2)
    //   bit 0 set → returning from level 1 (use ILINK1 / STATUS32_L1)
    //   neither   → treat as level 1 (shouldn't happen in practice)
    //
    // Procedure:
    //   1. Restore STATUS32 from shadow
    //   2. Clear the level bit in AUX_IRQ_LV12
    //   3. Jump to ILINK
    //   4. Suppress loop check for one cycle (like any branch)
    (void)op;
    uint32_t target;
    if (m_regs.aux_irq_lv12 & 0x02u)
    {
        // Return from level-2 interrupt
        m_regs.status32     = m_regs.status32_l2;
        m_regs.aux_irq_lv12 &= ~0x02u;
        target = m_regs.regs[REG_ILINK2];
    }
    else
    {
        // Return from level-1 interrupt (or exception)
        m_regs.status32     = m_regs.status32_l1;
        m_regs.aux_irq_lv12 &= ~0x01u;
        target = m_regs.regs[REG_ILINK1];
    }
    m_regs.allow_loop_check = false;
    clear_sleep(); // RTIE always wakes a sleeping core
    return target;
}

uint32_t Cpu::handleop32_BRK(uint32_t op)
{
    // BRK — software breakpoint.  For now, just halt.
    set_sleep();
    (void)op;
    return m_regs.pc + 4;
}

uint32_t Cpu::handleop32_ext05(uint32_t op)
{
    // Group 0x05 — DSP / extended arithmetic.
    // Same major field layout as group 0x04: sub-opcode in bits [21:16],
    // p-field operand modes, F flag, breg/creg/areg.
    // We reuse the ALU_OP macro from above — it's defined file-locally.
    //
    // Sub-opcode map (bits [21:16]):
    //   0x00 ASL  — arithmetic/logical shift left  (amount in c/u6/s12)
    //   0x01 LSR  — logical shift right
    //   0x02 ASR  — arithmetic shift right
    //   0x03 ROR  — rotate right (true rotate, not through carry)
    //   0x04 MUL64  — signed 64-bit multiply → MLO/MMID/MHI
    //   0x05 MULU64 — unsigned 64-bit multiply
    //   0x06 ADDS  — saturating add  (not used by Leapster BIOS)
    //   0x07 SUBS  — saturating sub
    //   0x08 DIVAW — division step
    //   0x0A ASLS  — saturating shift left
    //   0x0B ASRS  — saturating shift right
    //   0x28 ADDSDW — saturating packed add
    //   0x29 SUBSDW — saturating packed sub
    //   0x2F SOP group (SWAP, NORM, SAT16, NORMW, …)

    uint8_t sub = static_cast<uint8_t>((op >> 16) & 0x3Fu);

    // Helper lambdas for shift-with-carry-update
    auto do_shift_flags = [&](uint32_t result, uint32_t src, uint32_t sh, bool setf, bool carry_src_bit) {
        if (setf) {
            flags_nz(result);
            if (sh != 0) {
                if (carry_src_bit) flag_set_C(); else flag_clr_C();
            }
        }
    };

    switch (sub)
    {
    // ASL<.f> a,b,c  — shift left by (c & 31)
    // Carry = the bit shifted out of position 31, i.e. bv[31-(sh-1)] = bv[32-sh].
    // Guard against UB: (1u<<32) is undefined in C++; when sh==0 carry is unchanged.
    // Matches MAME arcompact_execute_ops_05.cpp handleop32_ASL_multiple_do_op.
    case 0x00:
    {
        uint8_t b = f32_breg(op), c = f32_creg(op), a = f32_areg(op);
        uint8_t p = f32_p(op); bool F = f32_F(op);
        switch (p) {
        case 0x00: { int sz = check_limm(b,c);
            uint32_t sh = m_regs.regs[c] & 31u, bv = m_regs.regs[b];
            uint32_t r = bv << sh;
            do_shift_flags(r, bv, sh, F, sh ? ((bv >> (32u - sh)) & 1u) != 0 : false);
            m_regs.regs[a] = r; return m_regs.pc + sz; }
        case 0x01: { int sz = check_limm(b);
            uint32_t sh = f32_u6(op) & 31u, bv = m_regs.regs[b];
            uint32_t r = bv << sh;
            do_shift_flags(r, bv, sh, F, sh ? ((bv >> (32u - sh)) & 1u) != 0 : false);
            m_regs.regs[a] = r; return m_regs.pc + sz; }
        case 0x02: { int sz = check_limm(b);
            uint32_t sh = static_cast<uint32_t>(f32_s12(op)) & 31u, bv = m_regs.regs[b];
            uint32_t r = bv << sh;
            do_shift_flags(r, bv, sh, F, sh ? ((bv >> (32u - sh)) & 1u) != 0 : false);
            m_regs.regs[b] = r; return m_regs.pc + sz; }
        case 0x03: { bool imm = (op>>5)&1; uint8_t cc = f32_condition(op);
            if (imm) { int sz = check_limm(b);
                if (check_condition(cc)) { uint32_t sh = f32_u6(op)&31u, bv = m_regs.regs[b];
                    uint32_t r = bv << sh; do_shift_flags(r,bv,sh,F,sh?((bv>>(32u-sh))&1u)!=0:false); m_regs.regs[b]=r; }
                return m_regs.pc + sz; }
            else { int sz = check_limm(b,c);
                if (check_condition(cc)) { uint32_t sh = m_regs.regs[c]&31u, bv = m_regs.regs[b];
                    uint32_t r = bv << sh; do_shift_flags(r,bv,sh,F,sh?((bv>>(32u-sh))&1u)!=0:false); m_regs.regs[b]=r; }
                return m_regs.pc + sz; } }
        } return m_regs.pc + 4;
    }

    // LSR<.f> a,b,c  — logical shift right
    case 0x01:
    {
        uint8_t b = f32_breg(op), c = f32_creg(op), a = f32_areg(op);
        uint8_t p = f32_p(op); bool F = f32_F(op);
        switch (p) {
        case 0x00: { int sz = check_limm(b,c);
            uint32_t sh = m_regs.regs[c]&31u, bv = m_regs.regs[b];
            uint32_t r = bv >> sh;
            do_shift_flags(r,bv,sh,F, sh ? ((bv>>(sh-1))&1u)!=0 : false);
            m_regs.regs[a]=r; return m_regs.pc+sz; }
        case 0x01: { int sz = check_limm(b);
            uint32_t sh = f32_u6(op)&31u, bv = m_regs.regs[b];
            uint32_t r = bv >> sh;
            do_shift_flags(r,bv,sh,F, sh ? ((bv>>(sh-1))&1u)!=0 : false);
            m_regs.regs[a]=r; return m_regs.pc+sz; }
        case 0x02: { int sz = check_limm(b);
            uint32_t sh = static_cast<uint32_t>(f32_s12(op))&31u, bv = m_regs.regs[b];
            uint32_t r = bv >> sh;
            do_shift_flags(r,bv,sh,F, sh ? ((bv>>(sh-1))&1u)!=0 : false);
            m_regs.regs[b]=r; return m_regs.pc+sz; }
        case 0x03: { bool imm = (op>>5)&1; uint8_t cc = f32_condition(op);
            if (imm) { int sz=check_limm(b);
                if (check_condition(cc)) { uint32_t sh=f32_u6(op)&31u,bv=m_regs.regs[b];
                    uint32_t r=bv>>sh; do_shift_flags(r,bv,sh,F,sh?((bv>>(sh-1))&1u)!=0:false); m_regs.regs[b]=r; }
                return m_regs.pc+sz; }
            else { int sz=check_limm(b,c);
                if (check_condition(cc)) { uint32_t sh=m_regs.regs[c]&31u,bv=m_regs.regs[b];
                    uint32_t r=bv>>sh; do_shift_flags(r,bv,sh,F,sh?((bv>>(sh-1))&1u)!=0:false); m_regs.regs[b]=r; }
                return m_regs.pc+sz; } }
        } return m_regs.pc+4;
    }

    // ASR<.f> a,b,c  — arithmetic shift right (sign-extending)
    case 0x02:
    {
        uint8_t b = f32_breg(op), c = f32_creg(op), a = f32_areg(op);
        uint8_t p = f32_p(op); bool F = f32_F(op);
        auto do_asr = [&](uint32_t bv, uint32_t sh) -> uint32_t {
            uint32_t r = bv >> sh;
            if (bv & 0x80000000u) r |= (0xFFFFFFFFu << (31u - sh));
            return r;
        };
        switch (p) {
        case 0x00: { int sz=check_limm(b,c); uint32_t sh=m_regs.regs[c]&31u,bv=m_regs.regs[b];
            uint32_t r=do_asr(bv,sh); do_shift_flags(r,bv,sh,F,sh?((bv>>(sh-1))&1u)!=0:false);
            m_regs.regs[a]=r; return m_regs.pc+sz; }
        case 0x01: { int sz=check_limm(b); uint32_t sh=f32_u6(op)&31u,bv=m_regs.regs[b];
            uint32_t r=do_asr(bv,sh); do_shift_flags(r,bv,sh,F,sh?((bv>>(sh-1))&1u)!=0:false);
            m_regs.regs[a]=r; return m_regs.pc+sz; }
        case 0x02: { int sz=check_limm(b); uint32_t sh=static_cast<uint32_t>(f32_s12(op))&31u,bv=m_regs.regs[b];
            uint32_t r=do_asr(bv,sh); do_shift_flags(r,bv,sh,F,sh?((bv>>(sh-1))&1u)!=0:false);
            m_regs.regs[b]=r; return m_regs.pc+sz; }
        case 0x03: { bool imm=(op>>5)&1; uint8_t cc=f32_condition(op);
            if (imm) { int sz=check_limm(b);
                if (check_condition(cc)) { uint32_t sh=f32_u6(op)&31u,bv=m_regs.regs[b];
                    uint32_t r=do_asr(bv,sh); do_shift_flags(r,bv,sh,F,sh?((bv>>(sh-1))&1u)!=0:false); m_regs.regs[b]=r; }
                return m_regs.pc+sz; }
            else { int sz=check_limm(b,c);
                if (check_condition(cc)) { uint32_t sh=m_regs.regs[c]&31u,bv=m_regs.regs[b];
                    uint32_t r=do_asr(bv,sh); do_shift_flags(r,bv,sh,F,sh?((bv>>(sh-1))&1u)!=0:false); m_regs.regs[b]=r; }
                return m_regs.pc+sz; } }
        } return m_regs.pc+4;
    }

    // ROR<.f> a,b,c  — true rotate right (no carry involvement)
    case 0x03:
    {
        uint8_t b = f32_breg(op), c = f32_creg(op), a = f32_areg(op);
        uint8_t p = f32_p(op); bool F = f32_F(op);
        auto do_ror = [](uint32_t bv, uint32_t sh) -> uint32_t {
            sh &= 31u;
            return (bv >> sh) | (bv << (31u - sh));
        };
        switch (p) {
        case 0x00: { int sz=check_limm(b,c); uint32_t sh=m_regs.regs[c],bv=m_regs.regs[b];
            uint32_t r=do_ror(bv,sh); if(F){flags_nz(r); if(sh){if((bv>>(sh-1))&1u) flag_set_C(); else flag_clr_C();}}
            m_regs.regs[a]=r; return m_regs.pc+sz; }
        case 0x01: { int sz=check_limm(b); uint32_t sh=f32_u6(op),bv=m_regs.regs[b];
            uint32_t r=do_ror(bv,sh); if(F){flags_nz(r); if(sh){if((bv>>(sh-1))&1u) flag_set_C(); else flag_clr_C();}}
            m_regs.regs[a]=r; return m_regs.pc+sz; }
        case 0x02: { int sz=check_limm(b); uint32_t sh=static_cast<uint32_t>(f32_s12(op)),bv=m_regs.regs[b];
            uint32_t r=do_ror(bv,sh); if(F){flags_nz(r); if(sh){if((bv>>(sh-1))&1u) flag_set_C(); else flag_clr_C();}}
            m_regs.regs[b]=r; return m_regs.pc+sz; }
        default: return m_regs.pc+4;
        }
    }

    // MUL64 — signed 64-bit multiply, result → MLO/MMID/MHI
    case 0x04:
    {
        uint8_t b = f32_breg(op), c = f32_creg(op);
        uint8_t p = f32_p(op);
        uint32_t src1 = m_regs.regs[b];
        //uint32_t src2 = 0;
		uint32_t src2 = m_regs.regs[c];
        int sz = 4;
        if      (p == 0x00) { sz = check_limm(b,c); src2 = m_regs.regs[c]; }
        else if (p == 0x01) { sz = check_limm(b);   src2 = f32_u6(op); }
        else if (p == 0x02) { sz = check_limm(b);   src2 = static_cast<uint32_t>(f32_s12(op)); }
        else if (p == 0x03) {
            bool imm = (op>>5)&1; uint8_t cc = f32_condition(op);
            if (imm) { sz=check_limm(b); if (!check_condition(cc)) return m_regs.pc+sz; src2=f32_u6(op); }
            else     { sz=check_limm(b,c); if (!check_condition(cc)) return m_regs.pc+sz; src2=m_regs.regs[c]; }
        }
        int64_t full = static_cast<int64_t>(static_cast<int32_t>(src1))
                     * static_cast<int64_t>(static_cast<int32_t>(src2));
        m_regs.regs[REG_MLO]  = static_cast<uint32_t>(full);
        m_regs.regs[REG_MMID] = static_cast<uint32_t>(full); // Leapster quirk
        m_regs.regs[REG_MHI]  = static_cast<uint32_t>(full >> 32);
        return m_regs.pc + sz;
    }

    // MULU64 — unsigned 64-bit multiply
    case 0x05:
    {
        uint8_t b = f32_breg(op), c = f32_creg(op);
        uint8_t p = f32_p(op);
        //uint32_t src1 = m_regs.regs[b], src2 = 0;
		uint32_t src1 = m_regs.regs[b], src2 = m_regs.regs[c];
        int sz = 4;
        if      (p == 0x00) { sz=check_limm(b,c); src2=m_regs.regs[c]; }
        else if (p == 0x01) { sz=check_limm(b);   src2=f32_u6(op); }
        else if (p == 0x02) { sz=check_limm(b);   src2=static_cast<uint32_t>(f32_s12(op)); }
        else if (p == 0x03) {
            bool imm=(op>>5)&1; uint8_t cc=f32_condition(op);
            if (imm) { sz=check_limm(b); if(!check_condition(cc)) return m_regs.pc+sz; src2=f32_u6(op); }
            else     { sz=check_limm(b,c); if(!check_condition(cc)) return m_regs.pc+sz; src2=m_regs.regs[c]; }
        }
        uint64_t full = static_cast<uint64_t>(src1) * static_cast<uint64_t>(src2);
        m_regs.regs[REG_MLO]  = static_cast<uint32_t>(full);
        m_regs.regs[REG_MMID] = static_cast<uint32_t>(full); // Leapster quirk
        m_regs.regs[REG_MHI]  = static_cast<uint32_t>(full >> 32);
        return m_regs.pc + sz;
    }

    // ADDS/SUBS/DIVAW/ASLS/ASRS — saturating/DSP ops.
    // The Leapster BIOS does use ADDS and SUBS in the DSP audio path.
    // Implement them as clamped operations for correctness.
    case 0x06: // ADDS — saturating signed add (clamp to INT32 range)
    {
        uint8_t b=f32_breg(op),c=f32_creg(op),a=f32_areg(op); uint8_t p=f32_p(op); bool F=f32_F(op);
        uint32_t src2=0; int sz=4;
        if(p==0x00){sz=check_limm(b,c);src2=m_regs.regs[c];}
        else if(p==0x01){sz=check_limm(b);src2=f32_u6(op);}
        else if(p==0x02){sz=check_limm(b);src2=static_cast<uint32_t>(f32_s12(op));}
        int64_t r = static_cast<int64_t>(static_cast<int32_t>(m_regs.regs[b]))
                  + static_cast<int64_t>(static_cast<int32_t>(src2));
        if (r > 0x7FFFFFFF) r = 0x7FFFFFFF;
        if (r < -0x80000000LL) r = -0x80000000LL;
        uint32_t result = static_cast<uint32_t>(static_cast<int32_t>(r));
        if(F) flags_nz(result);
        m_regs.regs[a]=result; return m_regs.pc+sz;
    }
    case 0x07: // SUBS — saturating signed sub
    {
        uint8_t b=f32_breg(op),c=f32_creg(op),a=f32_areg(op); uint8_t p=f32_p(op); bool F=f32_F(op);
        uint32_t src2=0; int sz=4;
        if(p==0x00){sz=check_limm(b,c);src2=m_regs.regs[c];}
        else if(p==0x01){sz=check_limm(b);src2=f32_u6(op);}
        else if(p==0x02){sz=check_limm(b);src2=static_cast<uint32_t>(f32_s12(op));}
        int64_t r = static_cast<int64_t>(static_cast<int32_t>(m_regs.regs[b]))
                  - static_cast<int64_t>(static_cast<int32_t>(src2));
        if (r > 0x7FFFFFFF) r = 0x7FFFFFFF;
        if (r < -0x80000000LL) r = -0x80000000LL;
        uint32_t result = static_cast<uint32_t>(static_cast<int32_t>(r));
        if(F) flags_nz(result);
        m_regs.regs[a]=result; return m_regs.pc+sz;
    }
    case 0x08: // DIVAW — division assist step (non-restoring)
    {
        // DIVAW performs one step of a non-restoring division algorithm.
        // result = (src1 >= 0) ? (src1 << 1) - src2 : (src1 << 1) + src2
        uint8_t b=f32_breg(op),c=f32_creg(op),a=f32_areg(op); uint8_t p=f32_p(op);
        uint32_t src2=0; int sz=4;
        if(p==0x00){sz=check_limm(b,c);src2=m_regs.regs[c];}
        else if(p==0x01){sz=check_limm(b);src2=f32_u6(op);}
        else if(p==0x02){sz=check_limm(b);src2=static_cast<uint32_t>(f32_s12(op));}
        int32_t bv = static_cast<int32_t>(m_regs.regs[b]);
        int32_t sv = static_cast<int32_t>(src2);
        int32_t result = (bv >= 0) ? ((bv << 1) - sv) : ((bv << 1) + sv);
        m_regs.regs[a] = static_cast<uint32_t>(result);
        return m_regs.pc+sz;
    }
    case 0x0A: // ASLS — arithmetic shift left, saturating
    {
        // Shift left, clamping to INT32 range
        uint8_t b=f32_breg(op),c=f32_creg(op),a=f32_areg(op); uint8_t p=f32_p(op); bool F=f32_F(op);
        uint32_t src2=0; int sz=4;
        if(p==0x00){sz=check_limm(b,c);src2=m_regs.regs[c];}
        else if(p==0x01){sz=check_limm(b);src2=f32_u6(op);}
        else if(p==0x02){sz=check_limm(b);src2=static_cast<uint32_t>(f32_s12(op));}
        uint32_t sh = src2 & 31u;
        int64_t r = static_cast<int64_t>(static_cast<int32_t>(m_regs.regs[b])) << sh;
        if (r > 0x7FFFFFFF) r = 0x7FFFFFFF;
        if (r < -0x80000000LL) r = -0x80000000LL;
        uint32_t result = static_cast<uint32_t>(static_cast<int32_t>(r));
        if(F) flags_nz(result);
        m_regs.regs[a]=result; return m_regs.pc+sz;
    }
    case 0x0B: // ASRS — arithmetic shift right, saturating (clamp to 16-bit range)
    {
        uint8_t b=f32_breg(op),c=f32_creg(op),a=f32_areg(op); uint8_t p=f32_p(op); bool F=f32_F(op);
        uint32_t src2=0; int sz=4;
        if(p==0x00){sz=check_limm(b,c);src2=m_regs.regs[c];}
        else if(p==0x01){sz=check_limm(b);src2=f32_u6(op);}
        else if(p==0x02){sz=check_limm(b);src2=static_cast<uint32_t>(f32_s12(op));}
        uint32_t sh = src2 & 31u;
        int32_t bv = static_cast<int32_t>(m_regs.regs[b]);
        int32_t r = bv >> sh;
        if (bv & 0x80000000) r |= static_cast<int32_t>(0xFFFFFFFF << (31 - sh));
        uint32_t result = static_cast<uint32_t>(r);
        if(F) flags_nz(result);
        m_regs.regs[a]=result; return m_regs.pc+sz;
    }

    // Group 0x05 single-operand sub-group (sub=0x2F): SWAP, NORM, NORMW, etc.
    case 0x2F:
    {
        uint8_t sop = static_cast<uint8_t>(op & 0x3Fu);
        uint8_t b = f32_breg(op), c = f32_creg(op);
        uint8_t p = f32_p(op); bool F = f32_F(op);
        uint32_t src = (p == 0x01) ? f32_u6(op) : m_regs.regs[c];
        int sz = (p == 0x00) ? check_limm(c) : 4;

        switch (sop)
        {
        case 0x00: // SWAP — swap high and low 16-bit halves
        {
            uint32_t r = ((src >> 16) | (src << 16));
            if (F) flags_nz(r);
            m_regs.regs[b] = r;
            return m_regs.pc + sz;
        }
        case 0x01: // NORM — count leading redundant sign bits
        {
            uint32_t r;
            if (src == 0 || src == 0xFFFFFFFFu) r = 31u;
            else if (src & 0x80000000u) {
                // Negative: count leading ones beyond the sign bit.
                // Invert so we can count leading zeros in the inverted value.
                uint32_t tmp = ~src; r = 0;
                while (r < 31 && !(tmp & 0x80000000u)) { tmp <<= 1; r++; }
                r--; // one leading one is the sign bit itself; subtract it
            } else {
                // Positive: count leading zeros beyond the sign bit.
                uint32_t tmp = src; r = 0;
                while (r < 31 && !(tmp & 0x80000000u)) { tmp <<= 1; r++; }
                r--; // one leading zero is always the sign bit itself; subtract it
            }
            if (F) flags_nz(src); // flags on original source
            m_regs.regs[b] = r;
            return m_regs.pc + sz;
        }
        case 0x08: // NORMW — norm on low 16 bits
        {
            int16_t s16 = static_cast<int16_t>(src & 0xFFFFu);
            uint32_t r;
            if (s16 == 0 || s16 == -1) r = 15u;
            else if (s16 < 0) {
                uint16_t tmp = static_cast<uint16_t>(~s16); r = 0;
                while (r < 15 && !(tmp & 0x8000u)) { tmp <<= 1; r++; }
                r--;
            } else {
                uint16_t tmp = static_cast<uint16_t>(s16); r = 0;
                while (r < 15 && !(tmp & 0x8000u)) { tmp <<= 1; r++; }
                r--;
            }
            m_regs.regs[b] = r;
            return m_regs.pc + sz;
        }
        default:
            // SAT16, RND16, ABSSW, ABSS, NEGSW, NEGS — fall through silently
            return m_regs.pc + sz;
        }
    }

    // Unknown/reserved sub-opcodes the Leapster BIOS uses in one small region
    // (UNKNOWN_05_0c / 05_10 / 05_14) — skip silently so we don't halt
    default:
        return m_regs.pc + 4;
    }
}

uint32_t Cpu::handleop32_ext_unimpl(uint32_t op, uint8_t major)
{
    // Extension instruction slots (0x06–0x0B).
    // The Leapster BIOS may use some of these for custom hardware ops.
    // Fire the fault callback so the debugger can log it, then skip.
    if (m_faultFn)
        m_faultFn(m_faultCtx, m_regs.pc, op, /*isIllegal=*/false);
    (void)major;
    return m_regs.pc + 4;
}

uint32_t Cpu::handle_jump_to_addr(bool delay, bool link, uint32_t addr, uint32_t next)
{
    if (delay)
    {
        m_regs.delay_active = true;
        m_regs.delay_link   = link;
        m_regs.delay_jump   = addr;
        // Do NOT set blink here — step() sets it after running the delay slot
        return next; // execute delay slot at next (current pc+4)
    }
    else
    {
        if (link) m_regs.regs[REG_BLINK] = next;
        m_regs.allow_loop_check = false;
        return addr;
    }
}

uint32_t Cpu::handle_jump_to_register(bool delay, bool link, uint32_t regIndex, uint32_t next, int flag)
{
    uint32_t addr = m_regs.regs[regIndex & 0x3Fu];

    // ARCompact: J.F [ilink1] / J.F [ilink2] — when the F bit is set and the
    // destination register is ILINK1 (29) or ILINK2 (30), restore STATUS32 from
    // the corresponding shadow register before jumping.  This is the ISR epilogue
    // path used when the handler opts out of RTIE (e.g. a tail-call return).
    // Without this, interrupts remain disabled after the first ISR exits.
    // Matches MAME arcompact_execute_ops_04_jump.cpp handle_jump_to_register().
    if (flag)
    {
        if (regIndex == REG_ILINK1)
        {
            m_regs.status32     = m_regs.status32_l1;
        }
        else if (regIndex == REG_ILINK2)
        {
            m_regs.status32     = m_regs.status32_l2;
        }
    }

    return handle_jump_to_addr(delay, link, addr, next);
}

// ---------------------------------------------------------------------------
// 16-bit opcode dispatch
// ---------------------------------------------------------------------------

uint32_t Cpu::dispatch16(uint16_t op, uint8_t grp)
{
    // grp = bits[15:11] of the 16-bit halfword.
    // Mapping matches MAME's 16-bit group structure exactly.
    switch (grp)
    {
    case 0x0C: return handleop16_0c(op);   // LD_S/LDB_S/LDW_S/ADD_S a,b,c
    case 0x0D: return handleop16_0d(op);   // ADD_S/SUB_S/ASL_S/ASR_S c,b,u3
    case 0x0E: return handleop16_0e(op);   // h-reg: ADD_S/MOV_S/CMP_S/MOV_S-h,b  (0111 0...)
    case 0x0F: return handleop16_0f(op);   // SOPs+ALU: J_S/JL_S/NOP_S/SUB_S/AND_S/... (0111 1...)
    case 0x10: return handleop16_12to16(op, grp); // LD_S  c,[b,u7]
    case 0x11: return handleop16_12to16(op, grp); // LDB_S c,[b,u5]
    case 0x12: return handleop16_12to16(op, grp); // LDW_S c,[b,u6]
    case 0x13: return handleop16_12to16(op, grp); // LDW_S.X c,[b,u6]
    case 0x14: return handleop16_12to16(op, grp); // ST_S  c,[b,u7]
    case 0x15: return handleop16_12to16(op, grp); // STB_S c,[b,u5]
    case 0x16: return handleop16_12to16(op, grp); // STW_S c,[b,u6]
    case 0x17: return handleop16_17(op);   // ASL_S/LSR_S/ASR_S/SUB_S/BSET_S/BCLR_S/BMSK_S/BTST_S b,b,u5
    case 0x18: return handleop16_18(op);   // SP-relative LD/ST/ADD/PUSH/POP
    case 0x19: return handleop16_19(op);   // GP-relative loads/add
    case 0x1A: return handleop16_1a(op);   // LD_S b,[pcl,u10]
    case 0x1B: return handleop16_1b(op);   // MOV_S b,u8
    case 0x1C: return handleop16_1c(op);   // ADD_S b,b,u7 / CMP_S b,u7
    case 0x1D: return handleop16_1d(op);   // BREQ_S b,0,s8 / BRNE_S b,0,s8
    case 0x1E: return handleop16_1e(op);   // B_S/BEQ_S/BNE_S/Bcc_S s7/s10
    case 0x1F: return handleop16_1f(op);   // BL_S s13
    default:
        if (m_faultFn)
            m_faultFn(m_faultCtx, m_regs.pc,
                      static_cast<uint32_t>(op), /*isIllegal=*/true);
        return m_regs.pc + 2;
    }
}

// ---------------------------------------------------------------------------
// 16-BIT OPCODE GROUPS — HOW THEY WORK
//
// The top 5 bits of the 16-bit halfword (bits [15:11]) select the group.
// Within each group, three 3-bit fields address registers:
//   b-reg: bits [10:8], expands via expand_reg16: 0-3 → r0-r3, 4-7 → r12-r15
//   c-reg: bits [7:5],  same expansion
//   a-reg: bits [2:0],  same expansion
//
// Some groups use a 6-bit "h" register field (f16_hreg) which accesses the
// full 64-entry register file including r0-r31 and the special registers.
//
// Immediates are zero-extended unless noted.  All 16-bit instructions are
// 2 bytes; 6 bytes if they use a LIMM (only h-register ops can do this).
//
// Branch targets: (pc & ~3) + sign_extend(offset) * 2
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Group 0x0C — LD_S/LDB_S/LDW_S/ADD_S  a,b,c   (3-register compact)
//
// Encoding:  0110 0bbb ccc? ?aaa
//   bit 3 = 0: loads (distinguishes by bit 4)
//   bit 4 = 0, bit 3 = 0: LD_S  a,[b+c]   (word)
//   bit 4 = 0, bit 3 = 1: LDB_S a,[b+c]   (byte)
//   bit 4 = 1, bit 3 = 0: LDW_S a,[b+c]   (halfword)
//   bit 4 = 1, bit 3 = 1: ADD_S a,b,c
// ---------------------------------------------------------------------------
uint32_t Cpu::handleop16_0c(uint16_t op)
{
    uint8_t a = f16_areg(op), b = f16_breg(op), c = f16_creg(op);
    uint32_t addr = m_regs.regs[b] + m_regs.regs[c];
    int sub = (op >> 3) & 3; // bits [4:3]
    switch (sub)
    {
    case 0: m_regs.regs[a] = READ32(addr); break; // LD_S
    case 1: m_regs.regs[a] = READ8 (addr); break; // LDB_S
    case 2: m_regs.regs[a] = READ16(addr); break; // LDW_S
    case 3: m_regs.regs[a] = m_regs.regs[b] + m_regs.regs[c]; break; // ADD_S
    }
    return m_regs.pc + 2;
}

// ---------------------------------------------------------------------------
// Group 0x0D — ADD_S/SUB_S/ASL_S/ASR_S  c,b,u3
//
// Encoding:  0110 1bbb ccc? ?uuu
//   bits [4:3] select operation:
//   00: ADD_S  c = b + u3
//   01: SUB_S  c = b - u3
//   10: ASL_S  c = b << u3
//   11: ASR_S  c = b >> u3 (arithmetic)
// ---------------------------------------------------------------------------
uint32_t Cpu::handleop16_0d(uint16_t op)
{
    uint8_t b = f16_breg(op), c = f16_creg(op);
    uint32_t u = f16_u3(op);
    int sub = (op >> 3) & 3;
    uint32_t result;
    switch (sub)
    {
    case 0: result = m_regs.regs[b] + u; break;
    case 1: result = m_regs.regs[b] - u; break;
    case 2: result = m_regs.regs[b] << u; break;
    default: {
        uint32_t src = m_regs.regs[b];
        result = src >> u;
        if (src & 0x80000000u) result |= (0xFFFFFFFFu << (31 - u));
        break;
    }
    }
    m_regs.regs[c] = result;
    return m_regs.pc + 2;
}

// ---------------------------------------------------------------------------
// Group 0x0E — h-register operations
//
// The "h" field (f16_hreg) gives a full 6-bit register index (r0–r63).
//
// Encoding:  0111 0bbb hhh? ?HHH
//   where h[5:3]=HHH, h[2:0]=hhh (split), recombined as f16_hreg()
//   bits [4:3] select sub-op:
//   00: ADD_S b,b,h   — b += h   (or LIMM)
//   01: MOV_S b,h     — b = h    (or LIMM)
//   10: CMP_S b,h     — flags from b-h (no writeback), always sets flags
//   11: MOV_S h,b     — h = b
//
// Special encodings within sub-op 0x11 (bits [10:8]=0, [7:5]=sub):
//   0: J_S [b]        — jump to regs[b]
//   1: J_S.D [b]      — jump to regs[b] with delay slot
//   2: JL_S [b]       — jump and link
//   3: JL_S.D [b]     — jump and link with delay slot
//   4: SUB_S.NE b,b,b — if Z==0: b -= b (but that's always 0, so it's just b=0 if NE)
//   7: NOP_S           — no-op
//   (UNIMP_S, JEQ/JNE/J [blink] etc. also live here)
// ---------------------------------------------------------------------------
uint32_t Cpu::handleop16_0e(uint16_t op)
{
    // Group 0x0E — "h-register" ops  (grp bits[15:11] = 0x0E)
    //
    // Encoding:  0111 0bbb hhh? ?HHH
    //   h (6-bit full register): h[5:3]=bits[7:5], h[2:0]=bits[2:0]
    //   b (compact expanded):    bits[10:8] via expand_reg16
    //   sub-op = bits[4:3]:
    //     00: ADD_S b,b,h
    //     01: MOV_S b,h
    //     10: CMP_S b,h  (always sets flags)
    //     11: Jump/MOV_S h,b/NOP_S/etc. (see below)
    //
    // sub=11 encodings (from MAME arcompact_execute_ops_0f_00*.cpp):
    //   bits[7:5]=sss, bits[2:0]=HHH, bits[10:8]=braw
    //   J_S    [b]:         sss=000, HHH=000  (0111 1bbb 0000 0000)
    //   J_S.D  [b]:         sss=001, HHH=000  (0111 1bbb 0010 0000)
    //   JL_S   [b]:         sss=010, HHH=000  (0111 1bbb 0100 0000)
    //   JL_S.D [b]:         sss=011, HHH=000  (0111 1bbb 0110 0000)
    //   SUB_S.NE b,b,b:     sss=110, HHH=000  (0111 1bbb 1100 0000)
    //   NOP_S:              braw=000, sss=111, HHH=000  (0111 1000 1110 0000)
    //   UNIMP_S:            braw=001, sss=111, HHH=000
    //   JEQ_S [blink]:      braw=100, sss=111, HHH=000
    //   JNE_S [blink]:      braw=101, sss=111, HHH=000
    //   J_S   [blink]:      braw=110, sss=111, HHH=000
    //   J_S.D [blink]:      braw=111, sss=111, HHH=000

    uint8_t h    = f16_hreg(op);
    uint8_t b    = f16_breg(op);
    uint8_t braw = static_cast<uint8_t>((op >> 8) & 0x07u);
    int     sub  = (op >> 3) & 0x03;

    switch (sub)
    {
    case 0x00: { // ADD_S b,b,h
        int size = check_limm16(h);
        m_regs.regs[b] += m_regs.regs[h];
        return m_regs.pc + size;
    }
    case 0x01: { // MOV_S b,h
        int size = check_limm16(h);
        m_regs.regs[b] = m_regs.regs[h];
        return m_regs.pc + size;
    }
    case 0x02: { // CMP_S b,h — always sets flags
        int size = check_limm16(h);
        uint32_t result = m_regs.regs[b] - m_regs.regs[h];
        flags_sub(result, m_regs.regs[b], m_regs.regs[h]);
        return m_regs.pc + size;
    }
    case 0x03:
        // Group 0x0E, sub=3: MOV_S h,b  (0111 0bbb hhh1 1HHH)
        // This is the only encoding in group 0x0E with bits[4:3]=11.
        // J_S / JL_S / NOP_S etc. are group 0x0F (0111 1...), not 0x0E.
        m_regs.regs[h] = m_regs.regs[b];
        return m_regs.pc + 2;
    }
    return m_regs.pc + 2;
}

// ---------------------------------------------------------------------------
// Group 0x0F — General compact SOPs and misc
//
// Encoding:  0111 1bbb ccc? ssss
// Sub-ops selected by bits [4:0]:
//   0x02: SUB_S b,b,c
//   0x04: AND_S b,b,c
//   0x05: OR_S  b,b,c
//   0x06: BIC_S b,b,c
//   0x07: XOR_S b,b,c
//   0x0B: TST_S b,c    (sets flags, no writeback)
//   0x0C: MUL64_S 0,b,c
//   0x0D: SEXB_S b,c
//   0x0E: SEXW_S b,c
//   0x0F: EXTB_S b,c
//   0x10: EXTW_S b,c
//   0x11: ABS_S b,c
//   0x12: NOT_S b,c
//   0x13: NEG_S b,c
//   0x14: ADD1_S b,b,c
//   0x15: ADD2_S b,b,c
//   0x16: ADD3_S b,b,c
//   0x18: ASL_S b,b,c  (multi-bit, amount from c)
//   0x19: LSR_S b,b,c
//   0x1A: ASR_S b,b,c
//   0x1B: ASL_S b,c    (single-bit shift, same as ASL by 1)
//   0x1C: ASR_S b,c    (single bit)
//   0x1D: LSR_S b,c    (single bit)
//   0x1E: TRAP_S u6    (bits [10:5] are u6)
//   0x1F: BRK_S
// ---------------------------------------------------------------------------
uint32_t Cpu::handleop16_0f(uint16_t op)
{
    uint8_t b   = f16_breg(op), c = f16_creg(op);
    uint8_t braw = static_cast<uint8_t>((op >> 8) & 0x07u);
    int     sub = op & 0x1F;

    switch (sub)
    {
    case 0x00: { // SOPs — sub2 = bits[7:5] selects J/JL/NOP/UNIMP/SUB_S.NE/ZOPs
        uint8_t sub2 = static_cast<uint8_t>((op >> 5) & 0x07u);

        switch (sub2)
        {
        case 0x00:  // J_S [b]
            return m_regs.regs[b];

        case 0x01:  // J_S.D [b]
            m_regs.delay_active = true;
            m_regs.delay_jump   = m_regs.regs[b];
            m_regs.delay_link   = false;
            return m_regs.pc + 2;

        case 0x02:  // JL_S [b]
            m_regs.regs[REG_BLINK]  = m_regs.pc + 2;
            return m_regs.regs[b];

        case 0x03:  // JL_S.D [b]
            m_regs.delay_active = true;
            m_regs.delay_jump   = m_regs.regs[b];
            m_regs.delay_link   = true;
            return m_regs.pc + 2;

        case 0x06:  // SUB_S.NE b,b,b — zero b if Z==0
            if (!flag_Z()) m_regs.regs[b] = 0;
            return m_regs.pc + 2;

        case 0x07: { // ZOPs — keyed by braw (bits[10:8])
            switch (braw)
            {
            case 0x00: return m_regs.pc + 2;  // NOP_S
            case 0x01: set_sleep(); return m_regs.pc + 2;  // UNIMP_S
            case 0x04:  // JEQ_S [blink]
                if (flag_Z())  { return m_regs.regs[REG_BLINK]; }
                return m_regs.pc + 2;
            case 0x05:  // JNE_S [blink]
                if (!flag_Z()) { return m_regs.regs[REG_BLINK]; }
                return m_regs.pc + 2;
            case 0x06:  // J_S [blink]
                return m_regs.regs[REG_BLINK];
            case 0x07:  // J_S.D [blink]
                m_regs.delay_active = true;
                m_regs.delay_jump   = m_regs.regs[REG_BLINK];
                m_regs.delay_link   = false;
                return m_regs.pc + 2;
            default: return m_regs.pc + 2;
            }
        }
        default: return m_regs.pc + 2;
        }
    }
    case 0x02: m_regs.regs[b] = m_regs.regs[b] - m_regs.regs[c]; break; // SUB_S
    case 0x04: m_regs.regs[b] = m_regs.regs[b] & m_regs.regs[c]; break; // AND_S
    case 0x05: m_regs.regs[b] = m_regs.regs[b] | m_regs.regs[c]; break; // OR_S
    case 0x06: m_regs.regs[b] = m_regs.regs[b] & ~m_regs.regs[c]; break; // BIC_S
    case 0x07: m_regs.regs[b] = m_regs.regs[b] ^ m_regs.regs[c]; break; // XOR_S
    case 0x0B: { // TST_S — sets flags, no writeback
        uint32_t r = m_regs.regs[b] & m_regs.regs[c];
        flags_nz(r);
        break;
    }
    case 0x0C: { // MUL64_S
        int64_t r = static_cast<int64_t>(static_cast<int32_t>(m_regs.regs[b]))
                  * static_cast<int64_t>(static_cast<int32_t>(m_regs.regs[c]));
        m_regs.regs[REG_MLO]  = static_cast<uint32_t>(r);
        m_regs.regs[REG_MMID] = static_cast<uint32_t>(r); // hardware quirk
        m_regs.regs[REG_MHI]  = static_cast<uint32_t>(r >> 32);
        break;
    }
    case 0x0D: // SEXB_S
        //m_regs.regs[b] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(m_regs.regs[c] & 0xFF)));
        m_regs.regs[b] = sext(m_regs.regs[c], 8);
		break;
    case 0x0E: // SEXW_S
        //m_regs.regs[b] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(m_regs.regs[c] & 0xFFFF)));
        m_regs.regs[b] = sext(m_regs.regs[c], 16);
		break;
    case 0x0F: m_regs.regs[b] = m_regs.regs[c] & 0xFFu;   break; // EXTB_S
    case 0x10: m_regs.regs[b] = m_regs.regs[c] & 0xFFFFu; break; // EXTW_S
    case 0x11: { // ABS_S
        int32_t v = static_cast<int32_t>(m_regs.regs[c]);
        //m_regs.regs[b] = static_cast<uint32_t>(v < 0 ? -v : v);
       if (v & 0x80000000u)
		   m_regs.regs[b] = 0x80000000u - (m_regs.regs[c] & 0x7FFFFFFFu);
	   else
		   m_regs.regs[b] = v;
		break;
    }
    case 0x12: m_regs.regs[b] = m_regs.regs[c] ^ 0xFFFFFFFF;          break; // NOT_S
    //case 0x13: m_regs.regs[b] = static_cast<uint32_t>(-static_cast<int32_t>(m_regs.regs[c])); break; // NEG_S
    case 0x13: m_regs.regs[b] = 0 - m_regs.regs[c]; break;// NEG_S
	case 0x14: m_regs.regs[b] += m_regs.regs[c] << 1;     break; // ADD1_S
    case 0x15: m_regs.regs[b] += m_regs.regs[c] << 2;     break; // ADD2_S
    case 0x16: m_regs.regs[b] += m_regs.regs[c] << 3;     break; // ADD3_S
    case 0x18: m_regs.regs[b] <<= (m_regs.regs[c] & 31u); break; // ASL_S b,b,c
    case 0x19: m_regs.regs[b] >>= (m_regs.regs[c] & 31u); break; // LSR_S b,b,c
    case 0x1A: { // ASR_S b,b,c (arithmetic)
        uint32_t src = m_regs.regs[b]; uint32_t sh = m_regs.regs[c] & 31u;
        m_regs.regs[b] = (src >> sh) | ((src & 0x80000000u) ? (0xFFFFFFFFu << (31u - sh)) : 0u);
        break;
    }
    case 0x1B: { // ASL_S b,c  single — shift c left by 1
        m_regs.regs[b] = m_regs.regs[c] << 1;
        break;
    }
    case 0x1C: { // ASR_S b,c single
        uint32_t src = m_regs.regs[c];
        m_regs.regs[b] = (src >> 1) | (src & 0x80000000u);
        break;
    }
    case 0x1D: // LSR_S b,c single
        m_regs.regs[b] = m_regs.regs[c] >> 1;
        break;
    case 0x1E: { // TRAP_S u6 — software trap (SWI to vector 8)
        // Mirrors handleop32_SWI: save pc of the TRAP_S itself to ILINK1,
        // snapshot STATUS32_L1, clear E1, jump to INTVECTORBASE + 0x40.
        // The u6 field (bits[10:5]) is the trap number; ARCompact A5 always
        // routes it to vector 8 regardless of u6, so we ignore u6 here.
        m_regs.regs[REG_ILINK1] = m_regs.pc;   // address of the TRAP_S itself
        m_regs.status32_l1      = m_regs.status32;
        m_regs.status32        &= ~static_cast<uint32_t>(STATUS32_E1);
        m_regs.allow_loop_check = false;
        return m_regs.intvectorbase + 0x40u;
    }
    case 0x1F: // BRK_S
        set_sleep();
        break;
    default:
        break;
    }
    return m_regs.pc + 2;
}

// ---------------------------------------------------------------------------
// Groups 0x12–0x16 — LD_S/LDB_S/LDW_S/LDW_S.X/ST_S with scaled offset
//
// 0x10 (0x10000>>11=0x10, but grp is bits[15:11]):
//   grp 0x10: LD_S  c,[b,u7]   — addr = regs[b] + u5*4  (u7 div 4)
//   grp 0x11: LDB_S c,[b,u5]   — addr = regs[b] + u5
//   grp 0x12: LDW_S c,[b,u6]   — addr = regs[b] + u5*2
//   grp 0x13: LDW_S.X c,[b,u6] — same but sign-extend
//   grp 0x14: ST_S  c,[b,u7]   — addr = regs[b] + u5*4
//   grp 0x15: STB_S c,[b,u5]   — addr = regs[b] + u5
//   grp 0x16: STW_S c,[b,u6]   — addr = regs[b] + u5*2
//
// (Note: grp values here are bits[15:11] of the halfword; 0x10=0b10000 etc.)
// ---------------------------------------------------------------------------
uint32_t Cpu::handleop16_12to16(uint16_t op, uint8_t grp)
{
    uint8_t b = f16_breg(op), c = f16_creg(op);
    uint32_t u5 = f16_u5(op); // raw 5-bit value, scaled by the instruction type
    uint32_t addr;

    switch (grp)
    {
    case 0x10: // LD_S c,[b,u7]  — u7 = u5*4
        addr = m_regs.regs[b] + (u5 << 2);
        m_regs.regs[c] = READ32(addr);
        break;
    case 0x11: // LDB_S c,[b,u5]
        addr = m_regs.regs[b] + u5;
        m_regs.regs[c] = READ8(addr);
        break;
    case 0x12: // LDW_S c,[b,u6]  — u6 = u5*2
        addr = m_regs.regs[b] + (u5 << 1);
        m_regs.regs[c] = READ16(addr);
        break;
    case 0x13: // LDW_S.X c,[b,u6]
        addr = m_regs.regs[b] + (u5 << 1);
        m_regs.regs[c] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(READ16(addr))));
        break;
    case 0x14: // ST_S c,[b,u7]
        addr = m_regs.regs[b] + (u5 << 2);
        WRITE32(addr, m_regs.regs[c]);
        break;
    case 0x15: // STB_S c,[b,u5]
        addr = m_regs.regs[b] + u5;
        WRITE8(addr, static_cast<uint8_t>(m_regs.regs[c]));
        break;
    case 0x16: // STW_S c,[b,u6]
        addr = m_regs.regs[b] + (u5 << 1);
        WRITE16(addr, static_cast<uint16_t>(m_regs.regs[c]));
        break;
    default:
        break;
    }
    return m_regs.pc + 2;
}

// ---------------------------------------------------------------------------
// Group 0x17 — ASL_S/LSR_S/ASR_S/SUB_S/BSET_S/BCLR_S/BMSK_S/BTST_S b,b,u5
//
// Encoding:  1011 1bbb ???u uuuu
// bits [7:5] select operation, u5 = bits [4:0]
// ---------------------------------------------------------------------------
uint32_t Cpu::handleop16_17(uint16_t op)
{
    uint8_t b = f16_breg(op);
    uint32_t u = f16_u5(op);
    int sub = (op >> 5) & 7;

    switch (sub)
    {
    case 0: m_regs.regs[b] <<= (u & 31u); break; // ASL_S
    case 1: m_regs.regs[b] >>= (u & 31u); break; // LSR_S
    case 2: { // ASR_S
        uint32_t src = m_regs.regs[b]; uint32_t sh = u & 31u;
        m_regs.regs[b] = (src >> sh) | ((src & 0x80000000u) ? (0xFFFFFFFFu << (31u - sh)) : 0u);
        break;
    }
    case 3: m_regs.regs[b] -= u; break; // SUB_S
    case 4: m_regs.regs[b] |= (1u << (u & 31u)); break;          // BSET_S
    case 5: m_regs.regs[b] &= ~(1u << (u & 31u)); break;         // BCLR_S
    case 6: m_regs.regs[b] &= (1u << ((u & 31u) + 1u)) - 1u; break; // BMSK_S
    case 7: { // BTST_S — sets flags, no writeback
        uint32_t r = m_regs.regs[b] & (1u << (u & 31u));
        flags_nz(r);
        break;
    }
    }
    return m_regs.pc + 2;
}

// ---------------------------------------------------------------------------
// Group 0x18 — SP-relative load/store/add + PUSH/POP
//
// Encoding:  1100 0bbb ???u uuuu
// bits [7:5] select:
//   0: LD_S b,[sp,u7]   — addr = sp + u5*4
//   1: LDB_S b,[sp,u7]  — addr = sp + u5*4  (dword-aligned even for byte)
//   2: ST_S b,[sp,u7]
//   3: STB_S b,[sp,u7]
//   4: ADD_S b,sp,u7    — b = sp + u5*4
//   5 (braw=0): ADD_S sp,sp,u7   sp += u5*4
//   5 (braw=1): SUB_S sp,sp,u7   sp -= u5*4
//   6: POP_S b / POP_S blink (braw=6 → blink)
//   7: PUSH_S b / PUSH_S blink
// ---------------------------------------------------------------------------
uint32_t Cpu::handleop16_18(uint16_t op)
{
    uint8_t b    = f16_breg(op);
    uint8_t braw = (op >> 8) & 7;
    uint32_t u   = f16_u5(op);
    int sub      = (op >> 5) & 7;

    switch (sub)
    {
    case 0: // LD_S b,[sp,u7]
        m_regs.regs[b] = READ32(m_regs.regs[REG_SP] + (u << 2));
        break;
    case 1: // LDB_S b,[sp,u7]
        m_regs.regs[b] = READ8(m_regs.regs[REG_SP] + (u << 2));
        break;
    case 2: // ST_S b,[sp,u7]
        WRITE32(m_regs.regs[REG_SP] + (u << 2), m_regs.regs[b]);
        break;
    case 3: // STB_S b,[sp,u7]
        WRITE8(m_regs.regs[REG_SP] + (u << 2), static_cast<uint8_t>(m_regs.regs[b]));
        break;
    case 4: // ADD_S b,sp,u7
        m_regs.regs[b] = m_regs.regs[REG_SP] + (u << 2);
        break;
    case 5: // ADD_S/SUB_S sp,sp,u7
        if (braw == 0) m_regs.regs[REG_SP] += (u << 2);
        else           m_regs.regs[REG_SP] -= (u << 2);
        break;
    case 6: // POP_S b or POP_S [blink]
        // MAME: bits[4:0]==0x01 → POP_S b, bits[4:0]==0x11 → POP_S [blink]
        {
            uint32_t popAddr  = m_regs.regs[REG_SP];
            uint32_t popValue = READ32(popAddr);
            bool     isBlink  = (op & 0x1F) == 0x11;
            if (isBlink) {
                m_regs.regs[REG_BLINK] = popValue;
            } else {
                m_regs.regs[b] = popValue;
            }
            m_regs.regs[REG_SP] += 4;
            STACK_LOG(false, popValue, popAddr, m_regs.regs[REG_SP],
                      isBlink ? "blink" : arcRegName(b));
        }
        break;
    case 7: // PUSH_S b or PUSH_S [blink]
        // MAME: bits[4:0]==0x01 → PUSH_S b, bits[4:0]==0x11 → PUSH_S [blink]
        {
            bool     isBlink   = (op & 0x1F) == 0x11;
            uint32_t pushValue = isBlink ? m_regs.regs[REG_BLINK]
                                         : m_regs.regs[b];
            m_regs.regs[REG_SP] -= 4;
            uint32_t pushAddr = m_regs.regs[REG_SP];
            WRITE32(pushAddr, pushValue);
            STACK_LOG(true, pushValue, pushAddr, m_regs.regs[REG_SP],
                      isBlink ? "blink" : arcRegName(b));
        }
        break;
    }
    return m_regs.pc + 2;
}

// ---------------------------------------------------------------------------
// Group 0x19 — GP-relative / PCL-relative loads and LD_S b,[pcl,u10]
//
// Encoding:  1101 0bbb uuuu uuuu  (LD_S b,[pcl,u10])
// Encoding:  1101 1bbb uuuu uuuu  (MOV_S b,u8)
// These are dispatched as grp 0x1A by dispatch16 — group 0x19 handles GP-relative.
//
// GP-relative (grp=0x19): address = gp + scaled_offset
//   bits [10:9] select:
//   00: LD_S r0,[gp,s11]   — offset [8:0] sign-extended × 4
//   01: LDB_S r0,[gp,s9]   — offset [7:0] sign-extended
//   10: LDW_S r0,[gp,s10]  — offset [8:0] sign-extended × 2
//   11: ADD_S r0,gp,s11
// ---------------------------------------------------------------------------
uint32_t Cpu::handleop16_19(uint16_t op)
{
    int sub = (op >> 9) & 3;
    int32_t offset;
    switch (sub)
    {
    case 0: { // LD_S r0,[gp,s11]
        offset = sext(op & 0x1FFu, 9) * 4;
        m_regs.regs[0] = READ32(m_regs.regs[REG_GP] + static_cast<uint32_t>(offset));
        break;
    }
    case 1: { // LDB_S r0,[gp,s9]
        offset = sext(op & 0x1FFu, 9);
        m_regs.regs[0] = READ8(m_regs.regs[REG_GP] + static_cast<uint32_t>(offset));
        break;
    }
    case 2: { // LDW_S r0,[gp,s10]
        offset = sext(op & 0x1FFu, 9) * 2;
        m_regs.regs[0] = READ16(m_regs.regs[REG_GP] + static_cast<uint32_t>(offset));
        break;
    }
    case 3: { // ADD_S r0,gp,s11
        offset = sext(op & 0x1FFu, 9) * 4;
        m_regs.regs[0] = m_regs.regs[REG_GP] + static_cast<uint32_t>(offset);
        break;
    }
    }
    return m_regs.pc + 2;
}

// ---------------------------------------------------------------------------
// Group 0x1A — MOV_S b,u8 / ADD_S b,b,u7 / CMP_S b,u7 / BREQ_S / BRNE_S
//              and LD_S b,[pcl,u10]
//
// Dispatched here for both grp=0x1A and grp=0x1B by dispatch16 based on
// how groups were split in Cpu.h.  Let's be precise about what dispatch16
// sends to handleop16_19 vs handleop16_1a:
//
//   grp 0x1A (bits[15:11] = 11010): LD_S b,[pcl,u10]  and  MOV_S b,u8
//   The split is bit 11 (bit[10] in the 16-bit word):
//     bit[10]=0: LD_S b,[pcl,u10]   b = mem32[pcl + u8*4]
//     bit[10]=1: MOV_S b,u8         b = u8
//   Wait — let me use MAME's actual group split:
//     grp = bits[15:11]:
//     0x1A = 0b11010: bit[10]=0: LD_S b,[pcl,u8<<2]
//     0x1B = 0b11011: bit[10]=1: MOV_S b,u8
//   These are handled as separate grp values in dispatch16... but our dispatch16
//   sends both to handleop16_1a.  Let's detect using bit 11 of op.
// ---------------------------------------------------------------------------
uint32_t Cpu::handleop16_1a(uint16_t op)
{
    // grp 0x1A: LD_S b,[pcl,u10]
    // Encoding: 1101 0bbb uuuu uuuu
    // b = mem32[pcl + u8*4]  (u8 zero-extended, scaled by 4)
    uint8_t b = f16_breg(op);
    uint32_t u = f16_u8(op);
    m_regs.regs[b] = READ32(m_regs.regs[REG_PCL] + (u << 2));
    return m_regs.pc + 2;
}

uint32_t Cpu::handleop16_1b(uint16_t op)
{
    // grp 0x1B: MOV_S b,u8
    // Encoding: 1101 1bbb uuuu uuuu
    uint8_t b = f16_breg(op);
    m_regs.regs[b] = f16_u8(op);
    return m_regs.pc + 2;
}

uint32_t Cpu::handleop16_1c(uint16_t op)
{
    // grp 0x1C: ADD_S b,b,u7  (bit[7]=0) / CMP_S b,u7  (bit[7]=1)
    // Encoding: 1110 0bbb suuu uuuu
    uint8_t b = f16_breg(op);
    if ((op >> 7) & 1) {
        // CMP_S b,u7 — always sets flags, no writeback
        uint32_t u = op & 0x7Fu;
        uint32_t result = m_regs.regs[b] - u;
        flags_sub(result, m_regs.regs[b], u);
    } else {
        // ADD_S b,b,u7
        m_regs.regs[b] += (op & 0x7Fu);
    }
    return m_regs.pc + 2;
}

uint32_t Cpu::handleop16_1d(uint16_t op)
{
    // grp 0x1D: BREQ_S b,0,s8  (bit[7]=0) / BRNE_S b,0,s8  (bit[7]=1)
    // Encoding: 1110 1bbb suuu uuuu
    // Target = (pc & ~3) + sign_extend(s7, 7) * 2
    // Note: the 7-bit signed offset is in bits[6:0]; bit[7] selects EQ vs NE.
    uint8_t b = f16_breg(op);
    int32_t off = sext(op & 0x7Fu, 7);
    uint32_t target = (m_regs.pc & 0xFFFFFFFCu) + static_cast<uint32_t>(off * 2);
    bool ne_mode = (op >> 7) & 1;
    bool taken = ne_mode ? (m_regs.regs[b] != 0) : (m_regs.regs[b] == 0);
    if (taken) {
        m_regs.allow_loop_check = false;
        return target;
    }
    return m_regs.pc + 2;
}

uint32_t Cpu::handleop16_1e(uint16_t op)
{
    // grp 0x1E: B_S / BEQ_S / BNE_S / Bcc_S  (various widths)
    // Encoding: 1111 0??? ???? ????
    // bits[10:9] select sub-group:
    //   00: B_S   s10  — always branch, 9-bit offset
    //   01: BEQ_S s10
    //   10: BNE_S s10
    //   11: further sub-dispatch via bits[8:6]:
    //       000: BGT_S s7    010: BLT_S s7    100: BHI_S s7    110: BLO_S s7
    //       001: BGE_S s7    011: BLE_S s7    101: BHS_S s7    111: BLS_S s7
    // Target for s10: (pc & ~3) + sext(op[8:0], 9) * 2
    // Target for s7:  (pc & ~3) + sext(op[5:0], 6) * 2
    auto branch16 = [&](bool taken, int width) -> uint32_t {
        if (taken) {
            int32_t off = sext(op & ((1 << width) - 1), width);
            m_regs.allow_loop_check = false;
            return (m_regs.pc & 0xFFFFFFFCu) + static_cast<uint32_t>(off * 2);
        }
        return m_regs.pc + 2;
    };
    uint8_t sub = static_cast<uint8_t>((op >> 9) & 3);
    switch (sub)
    {
    case 0: return branch16(true,         9); // B_S
    case 1: return branch16(flag_Z(),     9); // BEQ_S
    case 2: return branch16(!flag_Z(),    9); // BNE_S
    case 3:
    {
        uint8_t sub2 = static_cast<uint8_t>((op >> 6) & 7);
        switch (sub2)
        {
        case 0: return branch16(check_condition(0x09), 6); // BGT_S
        case 1: return branch16(check_condition(0x0A), 6); // BGE_S
        case 2: return branch16(check_condition(0x0B), 6); // BLT_S
        case 3: return branch16(check_condition(0x0C), 6); // BLE_S
        case 4: return branch16(check_condition(0x0D), 6); // BHI_S
        case 5: return branch16(check_condition(0x06), 6); // BHS_S
        case 6: return branch16(check_condition(0x05), 6); // BLO_S
        case 7: return branch16(check_condition(0x0E), 6); // BLS_S
        }
    }
    }
    return m_regs.pc + 2;
}

uint32_t Cpu::handleop16_1f(uint16_t op)
{
    // grp 0x1F: BL_S s13
    // Encoding: 1111 1sss ssss ssss
    // offset = sext(op[10:0], 11) * 4  (word-aligned call)
    // BLINK = pc + 2
    // Target = (pc & ~3) + offset
    int32_t off = sext(op & 0x7FFu, 11);
    uint32_t target = (m_regs.pc & 0xFFFFFFFCu) + static_cast<uint32_t>(off * 4);
    m_regs.regs[REG_BLINK] = m_regs.pc + 2;
    return target;
}