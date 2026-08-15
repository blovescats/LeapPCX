#include "Tracer.h"
#include "hw/Bus.h"
#include "hw/Cpu.h"
#include <cstdio>
#include <cstddef>
#include <cstring>
#include <cctype>
#include <algorithm>
#include <vector>

// ---------------------------------------------------------------------------
// Tracer — instruction-level trace with MAME-compatible loop compression and
// independent hard-limit + occurrence-condition end-condition support.
//
// Hard limit   — fires BEFORE writing (limit acts as a safe cap).
// Occurrence   — fires AFTER writing the triggering instruction.
//
// Both may be active simultaneously; whichever triggers first ends the trace.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// String helpers
// ---------------------------------------------------------------------------

static std::string strToLower(const std::string &s)
{
    std::string out = s;
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(out[i])));
    return out;
}

// Extract the first whitespace-delimited token.
static std::string firstToken(const std::string &s)
{
    std::size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start])))
        ++start;
    std::size_t end = start;
    while (end < s.size() && !std::isspace(static_cast<unsigned char>(s[end])))
        ++end;
    return s.substr(start, end - start);
}

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

Tracer::Tracer()
    : m_bus(0)
    , m_cpu(0)
    , m_file(0)
    , m_written(0)
    , m_seen(0)
    , dumpRegs(false)
    , loopCompression(true)
    , pcOnly(false)
    , m_limit(0)
    , m_occMode(OccNone)
    , m_occPC(0)
    , m_occN(1)
    , m_occHits(0)
    , m_stopFn(0)
    , m_stopCtx(0)
    , m_nextdex(0)
    , m_loops(0)
{
    memset(m_history, 0, sizeof(m_history));
}

Tracer::~Tracer()
{
    close();
}

// ---------------------------------------------------------------------------
// End-condition setters
// ---------------------------------------------------------------------------

void Tracer::setLimit(uint64_t maxInsns)
{
    m_limit = maxInsns;
}

void Tracer::setEndPC(uint32_t pc, uint32_t n)
{
    m_occMode = OccPC;
    m_occPC   = pc;
    m_occN    = (n > 0) ? n : 1;
    m_occHits = 0;
}

void Tracer::setEndMnemonic(const std::string &prefix, uint32_t n)
{
    m_occMode    = OccMnemonic;
    m_occMnemonic = strToLower(prefix);
    m_occN        = (n > 0) ? n : 1;
    m_occHits     = 0;
}

void Tracer::clearOccurrenceCondition()
{
    m_occMode = OccNone;
    m_occHits = 0;
}

void Tracer::clearAllConditions()
{
    m_limit   = 0;
    m_occMode = OccNone;
    m_occHits = 0;
}

// ---------------------------------------------------------------------------
// open / close
// ---------------------------------------------------------------------------

bool Tracer::open(const std::string &path)
{
    close();
    m_written = 0;
    m_seen    = 0;
    m_nextdex = 0;
    m_loops   = 0;
    m_occHits = 0;
    memset(m_history, 0, sizeof(m_history));

    m_file = fopen(path.c_str(), "w");
    return (m_file != 0);
}

void Tracer::close()
{
    if (m_file) {
        flushLoop();
        fflush(m_file);
        fclose(m_file);
        m_file = 0;
    }
    m_nextdex = 0;
    m_loops   = 0;
    memset(m_history, 0, sizeof(m_history));
}

// ---------------------------------------------------------------------------
// writeRawLine — used by EmulatorCore to append register dump lines
// ---------------------------------------------------------------------------
void Tracer::writeRawLine(const std::string &line)
{
    if (!m_file) return;
    fprintf(m_file, "%s\n", line.c_str());
}

// ---------------------------------------------------------------------------
// onInterrupt — emit MAME-style "[interrupted at ..., IRQ ...]" annotation.
//
// Flushes any pending loop-compression suppression count first so the
// annotation lands at the correct point in the file relative to suppressed
// instructions, then writes the line and fires an fflush so it's visible
// immediately even if the emulator is paused/stopped right after.
// ---------------------------------------------------------------------------
void Tracer::onInterrupt(uint32_t pc, int vector)
{
    if (!m_file) return;
    flushLoop();
    fprintf(m_file, " [interrupted at %08X, IRQ %d]\n", pc, vector);
    fflush(m_file);
}

// ---------------------------------------------------------------------------
// irqTraceCallback — static trampoline, called by Cpu::check_interrupts()
// ---------------------------------------------------------------------------
void Tracer::irqTraceCallback(void *ctx, uint32_t pc, int vector)
{
    Tracer *self = static_cast<Tracer *>(ctx);
    if (self)
        self->onInterrupt(pc, vector);
}

// ---------------------------------------------------------------------------
// busRead16 — ArcDisasm::ReadFn adapter
// ---------------------------------------------------------------------------
uint16_t Tracer::busRead16(uint32_t addr, void *ctx)
{
    Tracer *self = static_cast<Tracer *>(ctx);
    if (!self->m_bus) return 0;
    return self->m_bus->read16(addr & 0xFFFFFFFEu);
}

// ---------------------------------------------------------------------------
// writeLine — unconditionally write one instruction line, return disassembly.
//
// When pcOnly is true only the bare program counter is written to the file
// (e.g. "400702C4\n").  Disassembly is still performed so that an active
// OccMnemonic end-condition can match against the returned string; it is
// simply not written.  When pcOnly is false the full MAME-format line is
// written as before ("400702C4: J_S.D [blink]\n").
// ---------------------------------------------------------------------------
std::string Tracer::writeLine(uint32_t pc)
{
    std::string mnem = ArcDisasm::disassemble(pc, &Tracer::busRead16, this);
    if (pcOnly)
        fprintf(m_file, "%08X\n", pc);
    else
        fprintf(m_file, "%08X: %s\n", pc, mnem.c_str());
    ++m_written;
    if ((m_written & 0xFFF) == 0)
        fflush(m_file);
    return mnem;
}

// ---------------------------------------------------------------------------
// flushLoop — emit the loop annotation if any instructions were suppressed
// ---------------------------------------------------------------------------
void Tracer::flushLoop()
{
    if (m_loops != 0) {
        fprintf(m_file, "\n   (loops for %d instructions)\n\n", m_loops);
        m_loops = 0;
        fflush(m_file);
    }
}

// ---------------------------------------------------------------------------
// mnemonicMatches — true if first token of 'disasm' starts with m_occMnemonic
// ---------------------------------------------------------------------------
bool Tracer::mnemonicMatches(const std::string &disasm) const
{
    if (m_occMnemonic.empty()) return false;
    std::string tok = strToLower(firstToken(disasm));
    if (tok.size() < m_occMnemonic.size()) return false;
    return tok.compare(0, m_occMnemonic.size(), m_occMnemonic) == 0;
}

// ---------------------------------------------------------------------------
// regsToDump — compile-time list of registers printed before each trace line.
//
// Each entry is an OFFSET (in bytes) into an ArcRegs struct.  The macro
// REG_OFFSET(field) computes this for you.  Add, remove, or reorder entries
// freely; the dump line will always reflect the order defined here.
//
// Valid field names and what they map to:
//
//   General-purpose registers (regs[N], 0 <= N <= 25):
//     REG_OFFSET(regs[0])  .. REG_OFFSET(regs[25])   — r0 .. r25
//
//   Named special registers (also accessed via regs[N]):
//     REG_OFFSET(regs[REG_GP])        — r26, global pointer
//     REG_OFFSET(regs[REG_FP])        — r27, frame pointer
//     REG_OFFSET(regs[REG_SP])        — r28, stack pointer
//     REG_OFFSET(regs[REG_ILINK1])    — r29, level-1 IRQ return address
//     REG_OFFSET(regs[REG_ILINK2])    — r30, level-2 IRQ return address
//     REG_OFFSET(regs[REG_BLINK])     — r31, branch-and-link return address
//     REG_OFFSET(regs[REG_MLO])       — r57, multiply result low
//     REG_OFFSET(regs[REG_MMID])      — r58, multiply result mid
//     REG_OFFSET(regs[REG_MHI])       — r59, multiply result high
//     REG_OFFSET(regs[REG_LP_COUNT])  — r60, hardware loop counter
//     REG_OFFSET(regs[REG_PCL])       — r63, PC rounded down to 4-byte boundary
//
//   Architecture state fields (direct members of ArcRegs):
//     REG_OFFSET(pc)           — actual program counter (16-bit aligned)
//     REG_OFFSET(status32)     — flags: bit11=Z bit10=N bit9=C bit8=V bit2=E2 bit1=E1
//     REG_OFFSET(status32_l1)  — STATUS32 shadow saved on level-1 interrupt entry
//     REG_OFFSET(status32_l2)  — STATUS32 shadow saved on level-2 interrupt entry
//     REG_OFFSET(lp_start)     — AUX 0x02: hardware loop start address
//     REG_OFFSET(lp_end)       — AUX 0x03: hardware loop end address
//     REG_OFFSET(intvectorbase)— AUX 0x25: interrupt vector base
//     REG_OFFSET(aux_irq_lev)  — AUX 0x200: bitmask of level-2 IRQ lines
//     REG_OFFSET(aux_irq_lv12) — AUX 0x043: pending level-1/2 flags
//
// Example — dump r0-r5, blink, and status32 (the original 7-column format,
// extended with blink as the 7th column before status32):
//
//   static const size_t regsToDump[] = {
//       REG_OFFSET(regs[0]),
//       REG_OFFSET(regs[1]),
//       REG_OFFSET(regs[2]),
//       REG_OFFSET(regs[3]),
//       REG_OFFSET(regs[4]),
//       REG_OFFSET(regs[5]),
//       REG_OFFSET(regs[REG_BLINK]),
//       REG_OFFSET(status32),
//   };
// ---------------------------------------------------------------------------

#define REG_OFFSET(field) \
    (offsetof(ArcRegs, field))

// ---------------------------------------------------------------------------
// s_regsToDump — runtime-mutable list of registers printed before each trace
// line.  Initialised to the same set that was previously hard-coded as a
// const array.  Updated via Tracer::setRegsToDump() (called by the Options →
// Trace RegDump Settings dialog and by loadSettings() on startup).
// ---------------------------------------------------------------------------
static std::vector<size_t> s_regsToDump;

static void initDefaultRegsToDump()
{
    s_regsToDump.push_back(REG_OFFSET(regs[0]));
    s_regsToDump.push_back(REG_OFFSET(regs[1]));
    s_regsToDump.push_back(REG_OFFSET(regs[2]));
    s_regsToDump.push_back(REG_OFFSET(regs[3]));
    s_regsToDump.push_back(REG_OFFSET(regs[4]));
    s_regsToDump.push_back(REG_OFFSET(regs[5]));
    s_regsToDump.push_back(REG_OFFSET(regs[15]));
    s_regsToDump.push_back(REG_OFFSET(regs[REG_BLINK]));
    s_regsToDump.push_back(REG_OFFSET(status32));
}

void Tracer::setRegsToDump(const std::vector<size_t> &offsets)
{
    s_regsToDump = offsets;
}

const std::vector<size_t> &Tracer::getRegsToDump()
{
    if (s_regsToDump.empty())
        initDefaultRegsToDump();
    return s_regsToDump;
}

// ---------------------------------------------------------------------------
// recordInsn — per-instruction trace logic.
//
// Returns true if the tracer fired its stop callback and has closed itself,
// so traceCallback knows not to call close() a second time.
// ---------------------------------------------------------------------------
bool Tracer::recordInsn(uint32_t pc)
{
    // MAME does not emit a trace line for the very first instruction fetch at
    // the reset vector (0x40000000).  Drop it silently.
    if (m_written == 0 && pc == 0x40000000u)
        return false;

    // Count occurrences of this PC in the history ring buffer.
    int count = 0;
    for (int i = 0; i < TRACE_LOOPS; ++i)
        if (m_history[i] == pc)
            ++count;

    if (loopCompression) {
        if (count > 1) {
            ++m_loops;
            return false;
        }

        if (m_loops != 0) {
            fprintf(m_file, "\n   (loops for %d instructions)\n\n", m_loops);
            m_loops = 0;
        }
    }

    // Dump the registers listed in s_regsToDump before each instruction line.
    // Each entry is a byte offset into ArcRegs; the loop reads a uint32_t at
    // that offset and prints it as an 8-digit hex field, space-separated,
    // matching the MAME tracelog column layout.
    const std::vector<size_t> &rtd = getRegsToDump();
    if (dumpRegs && m_cpu && !rtd.empty()) {
        const ArcRegs &r = m_cpu->regs();
        const char *base = reinterpret_cast<const char *>(&r);
        for (int ri = 0; ri < static_cast<int>(rtd.size()); ++ri) {
            uint32_t val;
            memcpy(&val, base + rtd[static_cast<size_t>(ri)], sizeof(uint32_t));
            if (ri > 0) fputc(' ', m_file);
            fprintf(m_file, "%08X", val);
        }
        fputc('\n', m_file);
    }

    // Write this instruction and get back the disassembly for mnemonic check.
    std::string disasm = writeLine(pc);

    // Update ring buffer.
    m_nextdex = (m_nextdex + 1) % TRACE_LOOPS;
    m_history[m_nextdex] = pc;

    // -----------------------------------------------------------------------
    // Occurrence condition check — evaluated AFTER writing so the triggering
    // instruction is always present in the log.
    // -----------------------------------------------------------------------
    if (m_occMode != OccNone) {
        bool hit = false;
        switch (m_occMode) {
            case OccPC:
                hit = (pc == m_occPC);
                break;
            case OccMnemonic:
                hit = mnemonicMatches(disasm);
                break;
            default:
                break;
        }

        if (hit) {
            ++m_occHits;
            if (m_occHits >= m_occN) {
                uint64_t n = m_written;
                if (m_stopFn)
                    m_stopFn(m_stopCtx, n, StopEndCondition);
                close();
                return true;
            }
        }
    }

    return false;
}

// ---------------------------------------------------------------------------
// traceCallback — static, called by Cpu::step() before each instruction
// ---------------------------------------------------------------------------
void Tracer::traceCallback(void *ctx, uint32_t pc)
{
    Tracer *self = static_cast<Tracer *>(ctx);
    if (!self->m_file) return;

    // Count every instruction stepped through, including ones that will be
    // suppressed by loop compression.  The hard limit is checked against this
    // counter so that a tight busy-wait loop (which would otherwise hold
    // m_written constant) cannot prevent the tracer from ever stopping.
    ++self->m_seen;

    // Hard limit check: fires BEFORE writing.
    // Uses m_seen (total stepped) not m_written (lines written) so that
    // loop-compressed instructions count toward the limit.
    if (self->m_limit > 0 && self->m_seen > self->m_limit) {
        uint64_t n = self->m_written;
        if (self->m_stopFn)
            self->m_stopFn(self->m_stopCtx, n, StopLimit);
        self->close();
        return;
    }

    // Write instruction and check occurrence condition.
    self->recordInsn(pc);
}
