// ArcDisasm.cpp — ARCompact disassembler producing MAME-format strings.
//
// Mirrors the output of MAME's arcompact_disassembler (arcompact_dasm.cpp)
// so that LeapPCX traces can be diff'd side-by-side against MAME traces.
//
// Coverage priority: every opcode visible in leapster-mame-trace-excerpt.txt
// plus all common 32-bit and 16-bit encodings.  Unknown sub-encodings fall
// back to a hex dump that cannot be confused with a real mnemonic.

#include "ArcDisasm.h"
#include <sstream>
#include <iomanip>
#include <cstring>

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

namespace {

// Hex-format a 32-bit value as "0xxxxxxxxx" (lowercase, matching MAME)
static std::string hex32(uint32_t v)
{
    std::ostringstream ss;
    ss << "0x" << std::nouppercase << std::setfill('0') << std::setw(8) << std::hex << v;
    return ss.str();
}

// Signed decimal or hex depending on magnitude (matches MAME style for imm fields)
static std::string imm_s(int32_t v)
{
    if (v >= 0 && v < 0x10000) {
        std::ostringstream ss;
        ss << "0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << (uint32_t)v;
        return ss.str();
    }
    std::ostringstream ss;
    ss << "0x" << std::nouppercase << std::setfill('0') << std::setw(8) << std::hex << (uint32_t)v;
    return ss.str();
}

// Register name — matches MAME arcompact_disassembler reg_names[]
static const char *regname(uint8_t r)
{
    // 0-25: r0–r25 (general purpose), named "rN"
    // 26: GP, 27: FP (r27_FP), 28: SP (r28_SP), 29: ILINK1, 30: ILINK2, 31: BLINK
    // 60: LP_COUNT, 62: LIMM, 63: PCL
    static const char *table[64] = {
        "r0",  "r1",  "r2",  "r3",  "r4",  "r5",  "r6",  "r7",
        "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15",
        "r16", "r17", "r18", "r19", "r20", "r21", "r22", "r23",
        "r24", "r25", "r26", "r27_FP", "r28_SP", "r29", "r30", "BLINK",
        // 32-57: unused extensions
        "r32", "r33", "r34", "r35", "r36", "r37", "r38", "r39",
        "r40", "r41", "r42", "r43", "r44", "r45", "r46", "r47",
        "r48", "r49", "r50", "r51", "r52", "r53", "r54", "r55",
        "r56", "r57",
        // 58-63
        "r58", "r59", "LP_COUNT", "r61", "LIMM", "PCL"
    };
    return table[r & 0x3F];
}

// Condition-code suffix — matches MAME arcompact cc suffixes
static const char *cc_name(uint8_t cc)
{
    switch (cc & 0x1F) {
    case 0x00: return "";      // AL (always — omit suffix)
    case 0x01: return ".EQ";
    case 0x02: return ".NE";
    case 0x03: return ".PL";
    case 0x04: return ".MI";
    case 0x05: return ".CS";
    case 0x06: return ".CC";
    case 0x07: return ".VS";
    case 0x08: return ".VC";
    case 0x09: return ".GT";
    case 0x0A: return ".GE";
    case 0x0B: return ".LT";
    case 0x0C: return ".LE";
    case 0x0D: return ".HI";
    case 0x0E: return ".LS";
    case 0x0F: return ".PNZ";
    default:   return ".?";
    }
}

// Branch condition suffix in MAME's BRxx style — "HS", "LO", "HS", "LT", etc.
// BRcc uses a separate 3-bit condition table.
static const char *brcc_name(uint8_t brc)
{
    switch (brc & 7) {
    case 0: return "BREQ";
    case 1: return "BRNE";
    case 2: return "BRLT";
    case 3: return "BRGE";
    case 4: return "BRLO";
    case 5: return "BRHS";
    default: return "BRcc";
    }
}

// LD/ST data-size suffix
static const char *sz_suffix(uint8_t zz)
{
    switch (zz & 3) {
    case 0: return "";    // 32-bit word
    case 1: return ".B";  // byte
    case 2: return ".W";  // halfword
    case 3: return ".DW"; // double-word (rare)
    }
    return "";
}

// 32-bit field extractors (match Cpu.h helpers)
static uint8_t  f32_areg(uint32_t op)  { return (uint8_t)(op & 0x3F); }
static uint8_t  f32_breg(uint32_t op)  { return (uint8_t)(((op >> 24) & 7) | (((op >> 12) & 7) << 3)); }
static uint8_t  f32_creg(uint32_t op)  { return (uint8_t)((op >> 6) & 0x3F); }
static bool     f32_F   (uint32_t op)  { return (op & (1u << 15)) != 0; }
static uint8_t  f32_p   (uint32_t op)  { return (uint8_t)((op >> 22) & 3); }
static uint8_t  f32_cc  (uint32_t op)  { return (uint8_t)(op & 0x1F); }
static uint32_t f32_u6  (uint32_t op)  { return (op >> 6) & 0x3F; }
static int32_t  f32_s12 (uint32_t op)  {
    uint32_t raw = ((op & 0x3F) << 6) | ((op >> 6) & 0x3F);
    return (raw & 0x800) ? (int32_t)(raw | 0xFFFFF000u) : (int32_t)raw;
}

// 16-bit compact register expansion: 0–3 → r0–r3, 4–7 → r12–r15
static uint8_t expand16(uint8_t r3) { return (r3 > 3) ? (r3 + 8) : r3; }
static uint8_t f16_breg(uint16_t op) { return expand16((op >> 8) & 7); }
static uint8_t f16_creg(uint16_t op) { return expand16((op >> 5) & 7); }
static uint8_t f16_areg(uint16_t op) { return expand16(op & 7); }
// h-reg: full 6-bit index, assembled from bits [7:5] and [2:0]
static uint8_t f16_hreg(uint16_t op) { return (uint8_t)(((op & 7) << 3) | ((op >> 5) & 7)); }

// Sign-extend n-bit value from the low n bits of v
static int32_t sext(uint32_t v, int bits)
{
    uint32_t mask = 1u << (bits - 1);
    return (int32_t)((v ^ mask) - mask);
}

// -----------------------------------------------------------------------
// ALU mnemonic table for 32-bit group 0x04 sub-opcodes
// -----------------------------------------------------------------------
struct AluEntry { uint8_t subop; const char *mnem; };
static const AluEntry k_alu32[] = {
    {0x00,"ADD"}, {0x01,"ADC"}, {0x02,"SUB"}, {0x03,"SBC"},
    {0x04,"AND"}, {0x05,"OR"},  {0x06,"BIC"}, {0x07,"XOR"},
    {0x08,"MAX"}, {0x09,"MIN"}, {0x0A,"MOV"}, {0x0B,"TST"},
    {0x0C,"CMP"}, {0x0D,"RCMP"},{0x0E,"RSUB"},{0x0F,"BSET"},
    {0x10,"BCLR"},{0x11,"BTST"},{0x12,"BXOR"},{0x13,"BMSK"},
    {0x14,"ADD1"},{0x15,"ADD2"},{0x16,"ADD3"},{0x17,"SUB1"},
    {0x18,"SUB2"},{0x19,"SUB3"},{0x1A,"MPY"}, {0x1B,"MPYH"},
    {0x1C,"MPYHU"},{0x1D,"MPYU"},{0x28,"AND"},{0x29,"OR"},
    {0x2A,"XOR"}, {0x2B,"BIC"}, {0x2F,"NOT"},
    {0x30,"ASL"}, {0x31,"LSR"}, {0x32,"ASR"}, {0x33,"ROR"},
    {0x34,"MUL64"},{0x35,"MULU64"},{0x38,"SWAP"},{0x39,"NORM"},
    {0x3A,"SAT16"},{0x3B,"RND16"},{0x3C,"ABSSW"},{0x3D,"ABSS"},
    {0x3E,"NEGS"},{0x3F,"NEGSW"},
};

static const char *alu32_mnem(uint8_t sub)
{
    for (size_t i = 0; i < sizeof(k_alu32)/sizeof(k_alu32[0]); ++i)
        if (k_alu32[i].subop == sub) return k_alu32[i].mnem;
    return nullptr;
}

// -----------------------------------------------------------------------
// 32-bit disassemblers — one per major opcode group
// -----------------------------------------------------------------------

// Group 0x00 — B<cc><.D> s21
static std::string dis32_B(uint32_t op, uint32_t pc)
{
    // B<cc><.d> s21   encoding: 0000 0sss ssss sss0   SSSS SSSS SSNQ QQQQ
    //   cc   = bits [4:0]   (common32_get_condition)
    //   n    = bit  [5]     (delay slot flag)
    //   s21  = bits [26:17] (high 10) | bits [15:6] (low 10), sign-extend from bit 19
    // Matches MAME arcompactdasm_ops_00to01.cpp dasm32_B_cc_D_s21.
    bool    delay = (op >> 5) & 1;
    uint8_t cc    = f32_cc(op);   // bits [4:0] — was wrongly taken from [20:16]
    uint32_t addr = (op & 0x07fe0000u) >> 17;          // bits [26:17] → addr[9:0]
    addr |= ((op & 0x0000ffc0u) >> 6) << 10;           // bits [15:6]  → addr[19:10]
    int32_t  disp   = sext(addr, 20);
    uint32_t target = (pc & 0xFFFFFFFCu) + (uint32_t)(disp * 2);
    std::ostringstream s;
    s << "B" << cc_name(cc) << (delay ? ".D " : " ") << hex32(target);
    return s.str();
}

// Group 0x01 — BL / BLcc / BRcc
//
// Discriminant (matching MAME arcompact.cpp):
//   bit16 = 0 → BL group (Branch and Link)
//     bit17 = 0 → BL<cc><.d> s21   (conditional, s21 displacement)
//     bit17 = 1 → BL<.d> s25       (unconditional far, s25 displacement)
//   bit16 = 1 → BRcc (Branch on Compare)
//     bit4  = 0 → reg-reg comparison, condition in bits[3:0]
//     bit4  = 1 → reg-imm comparison, condition in bits[3:0]
//
// BL displacement (MAME handleop32_BL_cc_d_s21 / BL_d_s25):
//   addr  = (op & 0x07fc0000) >> 17    (bits[26:18] → addr bits[9:1])
//   addr |= ((op & 0x0000ffc0) >> 6) << 10  (bits[15:6] → addr bits[19:10])
//   For s25 only: addr |= (op & 0x0000000f) << 20  (bits[3:0] → addr bits[23:20])
//   sign-extend addr from bit20 (s21) or bit24 (s25)
//   realaddr = (pc & ~3) + addr*2
//
// BRcc displacement (MAME get_01_01_01_address_offset):
//   addr  = (op & 0x00fe0000) >> 17    (bits[23:17] → 7 bits)
//   addr |= ((op & 0x00008000) >> 15) << 7  (bit15 → bit7)
//   sign-extend from bit8, then realaddr = (pc & ~3) + addr*2
static std::string dis32_BL(uint32_t op, uint32_t pc)
{
    bool isBRcc = (op >> 16) & 1;  // bit 16 — matches MAME

    if (isBRcc) {
        // BRcc — bit 4 selects reg-reg vs reg-imm
        bool    cIsImm  = (op >> 4) & 1;
        uint8_t cond    = (uint8_t)(op & 0x0F);  // 4-bit condition code, bits[3:0]
        bool    delay   = (op >> 5) & 1;          // N bit (delay slot)
        uint8_t b       = f32_breg(op);           // standard split-field breg

        // Displacement: MAME get_01_01_01_address_offset
        uint32_t addr = (op & 0x00fe0000u) >> 17;
        addr |= ((op & 0x00008000u) >> 15) << 7;
        int32_t disp = sext(addr, 8);
        uint32_t target = (pc & 0xFFFFFFFCu) + (uint32_t)(disp * 2);

        // Condition name from the 4-bit code (maps to BRcc names)
        static const char *brcc4[] = {
            "BREQ","BRNE","BRLT","BRGE","BRLO","BRHS","BBIT0","BBIT1",
            "BRcc8","BRcc9","BRcc10","BRcc11","BRcc12","BRcc13","BBIT0","BBIT1"
        };
        std::ostringstream s;
        s << brcc4[cond & 0xF] << (delay ? ".D " : ".ND ") << regname(b) << ", ";
        if (cIsImm) {
            s << "0x" << std::nouppercase << std::setfill('0') << std::setw(2)
              << std::hex << f32_u6(op);
            s << " " << hex32(target);  // reg-imm: no "to "
        } else {
            s << regname(f32_creg(op));
            s << " to " << hex32(target);  // reg-reg: add "to "
        }
        return s.str();
    }

    // BL — bit 17 selects s21 vs s25
    bool isFar  = (op >> 17) & 1;  // bit17=1 → s25
    bool delay  = (op >> 5) & 1;   // N bit
    uint8_t cc  = (uint8_t)(op & 0x1Fu);  // condition code bits[4:0] for BL<cc>

    // Displacement (MAME BL_cc_d_s21 / BL_d_s25):
    uint32_t addr = (op & 0x07fc0000u) >> 17;
    addr |= ((op & 0x0000ffc0u) >> 6) << 10;
    if (isFar)
        addr |= (op & 0x0000000fu) << 20;
    int32_t disp = isFar ? sext(addr, 24) : sext(addr, 20);
    uint32_t target = (pc & 0xFFFFFFFCu) + (uint32_t)(disp * 2);

    std::ostringstream s;
    s << "BL" << cc_name(cc) << (delay ? ".D " : " ") << hex32(target);
    return s.str();
}

// Group 0x02 — LD (register + s9 offset)
//
// Encoding (32-bit, major=0x02):
//   [31:27]=0x02, [26:24]=breg[5:3], [23:16]=s[7:0], [15]=s[8],
//   [14:12]=breg[2:0], [11]=DI, [10:9]=aa, [8:7]=Z, [6]=X, [5:0]=areg
//
// The s9 offset lives exclusively in bits [23:16] (low 8 bits) and bit [15]
// (the sign/9th bit).  Bits [26:24] are the high breg field, not offset bits.
static std::string dis32_LD(uint32_t op, uint32_t pc)
{
    (void)pc;
    uint8_t a  = f32_areg(op);
    uint8_t b  = f32_breg(op);
    uint8_t zz = (uint8_t)((op >> 7) & 3);   // Z field: 0=word,1=byte,2=hword
    bool    X  = (op >> 6) & 1;               // sign-extend (bit 6)
    bool    di = (op >> 11) & 1;              // cache bypass / DI flag (bit 11)
    uint8_t aa = (uint8_t)((op >> 9) & 3);   // address writeback mode
    // Signed 9-bit offset: bits [23:16] are s[7:0], bit [15] is s[8].
    // Matches handleop32_LD_r_o in Cpu.cpp exactly.
    uint32_t s_raw = ((op >> 16) & 0xFFu) | (((op >> 15) & 1u) << 8);
    int32_t  off   = sext(s_raw, 9);
    const char *sz = sz_suffix(zz);
    std::ostringstream s;
    s << "LD" << sz;
    if (X)  s << ".X";
    if (di) s << ".DI";
    s << " " << regname(a) << " <- [" << regname(b);
    if (off < 0)
        s << ", -0x" << std::nouppercase << std::setfill('0') << std::setw(3) << std::hex << (uint32_t)(-off);
    else
        s << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(3) << std::hex << (uint32_t)off;
    s << "]";
    (void)aa;
    return s.str();
}

// Group 0x03 — ST (register + s9 offset)
//
// Encoding (32-bit, major=0x03):
//   [31:27]=0x03, [26:24]=breg[5:3], [23:16]=s[7:0], [15]=s[8],
//   [14:12]=breg[2:0], [11:6]=creg, [5]=DI, [4:3]=aa, [2:1]=Z, [0]=reserved
//
// Same s9 layout as LD: bits [23:16] = s[7:0], bit [15] = s[8].
// Matches handleop32_ST_r_o in Cpu.cpp exactly.
static std::string dis32_ST(uint32_t op, uint32_t pc)
{
    (void)pc;
    uint8_t c  = f32_creg(op);
    uint8_t b  = f32_breg(op);
    uint8_t zz = (uint8_t)((op >> 1) & 3);   // Z field: 0=word,1=byte,2=hword
    bool    di = (op >> 5) & 1;               // DI / cache bypass (bit 5)
    // Signed 9-bit offset: bits [23:16] are s[7:0], bit [15] is s[8].
    uint32_t s_raw = ((op >> 16) & 0xFFu) | (((op >> 15) & 1u) << 8);
    int32_t  off   = sext(s_raw, 9);
    // MAME ST format: "ST [rB, 0xOFF] <- rC"
    const char *sz = sz_suffix(zz);
    std::ostringstream s;
    s << "ST" << sz;
    if (di) s << ".DI";
    s << " [" << regname(b) << ", ";
    if (off < 0)
        s << "-0x" << std::nouppercase << std::setfill('0') << std::setw(3) << std::hex << (uint32_t)(-off);
    else
        s << "0x" << std::nouppercase << std::setfill('0') << std::setw(3) << std::hex << (uint32_t)off;
    s << "] <- " << regname(c);
    return s.str();
}

// Group 0x04 — general ALU / jumps / aux / loop
static std::string dis32_ALU(uint32_t op, uint32_t pc, uint32_t limm)
{
    uint8_t sub = (uint8_t)((op >> 16) & 0x3F);
    uint8_t b   = f32_breg(op);
    uint8_t c   = f32_creg(op);
    uint8_t a   = f32_areg(op);
    bool    F   = f32_F(op);
    uint8_t p   = f32_p(op);  // operand format

    // --- Special ops: J, J.D, JL, JL.D (sub 0x20–0x23) ---
    // Sub-opcode layout (matching MAME arcompact_execute_ops_04_jumps.cpp):
    //   0x20: J    (no delay, no link)
    //   0x21: J.D  (delay slot, no link)
    //   0x22: JL   (no delay, link → BLINK)
    //   0x23: JL.D (delay slot, link)
    // bit[5] = N (extra delay flag); p==3 = conditional form (cc in bits[4:0]).
    if (sub >= 0x20 && sub <= 0x23) {
        bool link      = (sub & 2) != 0;  // bit1: 0x22/0x23 are JL
        bool enc_delay = (sub & 1) != 0;  // bit0: 0x21/0x23 have delay slot in opcode
        bool n_bit     = (op >> 5) & 1;
        bool take_delay = enc_delay || n_bit;
        bool cond_form = (p == 3);
        uint8_t cc = f32_cc(op);
        std::ostringstream s;
        s << (link ? "JL" : "J");
        if (cond_form) s << cc_name(cc);
        if (take_delay) s << ".D";
        s << " ";
        if (b == 0x3E) {
            s << "[" << hex32(limm) << "]";
        } else {
            s << "[" << regname(b) << "]";
        }
        return s.str();
    }

    // LP  — sub 0x28 (matches MAME arcompact.cpp case 0x28 → handleop32_LP)
    if (sub == 0x28) {
        uint32_t raw = (op >> 6) & 0x3FF;
        int32_t disp = (int32_t)(raw << 1);
        uint32_t target = (pc & ~3u) + (uint32_t)disp;
        std::ostringstream s;
        s << "LP 0x" << std::nouppercase << std::setfill('0') << std::setw(8) << std::hex << target;
        return s.str();
    }
    // FLAG — sub 0x29 (matches MAME arcompact.cpp case 0x29 → handleop32_FLAG)
    if (sub == 0x29) {
        std::ostringstream s;
        if (p == 0) {
            s << "FLAG " << regname(c);
        } else if (p == 1) {
            s << "FLAG 0x" << std::nouppercase << std::hex << f32_u6(op);
        } else {
            s << "FLAG " << imm_s(f32_s12(op));
        }
        return s.str();
    }
    // LR — sub 0x2A (matches MAME arcompact.cpp case 0x2a → handleop32_LR)
    if (sub == 0x2A) {
        // LR b,[c/u6/s12] — load aux register into b-reg (NOT a-reg)
        std::ostringstream s;
        s << "LR " << regname(b) << " <- [";
        if (p == 0x00) {
            if (c == 0x3E) s << hex32(limm); else s << regname(c);
        } else if (p == 0x01) {
            s << "0x" << std::nouppercase << std::hex << f32_u6(op);
        } else {
            s << imm_s(f32_s12(op));
        }
        s << "]";
        return s.str();
    }
    // SR — sub 0x2B (matches MAME arcompact.cpp case 0x2b → handleop32_SR)
    if (sub == 0x2B) {
        // SR b,[c/u6/s12] — store b-reg value to aux register at address c/u6/s12
        std::ostringstream s;
        s << "SR ";
        if (p == 0x00) {
            if (c == 0x3E) s << "[" << hex32(limm) << "]"; else s << "[" << regname(c) << "]";
        } else if (p == 0x01) {
            s << "[0x" << std::nouppercase << std::hex << f32_u6(op) << "]";
        } else {
            s << "[" << imm_s(f32_s12(op)) << "]";
        }
        s << " <- " << regname(b);
        return s.str();
    }
    // MOV
    if (sub == 0x0A || sub == 0x30) {
        bool cc_form = (p == 3); // conditional form
        uint8_t cc_mov = f32_cc(op);
        std::ostringstream s;
        s << "MOV" << cc_name(cc_form ? cc_mov : 0);
        if (p == 1) {
            s << " " << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(8) << std::hex << f32_u6(op);
        } else if (p == 0) {
            // MOV p=0: destination is the B-field register, not A-field.
            // MAME handle04_MOV_f_a_b_c_helper_dasm uses regnames[breg].
            s << " " << regname(b) << ", " << (c == 0x3E ? hex32(limm) : regname(c));
        } else if (p == 2) {
            s << " " << regname(b) << ", " << imm_s(f32_s12(op));
        } else {
            // p==3: MOV<cc> b,c (conditional move)
            s << " " << regname(b) << ", " << (c == 0x3E ? hex32(limm) : regname(c));
        }
        return s.str();
    }
    // -----------------------------------------------------------------------
    // Single-operand group (sub 0x2F) — SOP / ZOP
    //
    // This sub-group contains:
    //   creg == 0x3F: ZOP (zero-operand) sub-group, selected by the breg field
    //     zop = breg = ((op>>24)&7) | (((op>>12)&7)<<3)
    //     zop 0x01 = SLEEP, 0x02 = SWI, 0x03 = SYNC, 0x04 = RTIE, 0x05 = BRK
    //   creg == 0x16: EX b,[c]
    //
    // MAME arcompactdasm.cpp dispatches this via the SOP table then ZOP table.
    // Previously these were incorrectly mapped as top-level sub-opcodes 0x2C-0x32.
    // -----------------------------------------------------------------------
    if (sub == 0x2F) {
        uint8_t sop = static_cast<uint8_t>(op & 0x3Fu);  // bits [5:0] = sop sub-opcode
        if (sop == 0x3F) {
            // ZOP: zero-operand opcodes — selected by the breg field
            uint8_t zop = f32_breg(op); // same field split as always
            switch (zop) {
            case 0x01: return "SLEEP";
            case 0x02: return "SWI / TRAP0";
            case 0x03: return "SYNC";
            case 0x04: return "RTIE";
            case 0x05: return "BRK";
            default: {
                std::ostringstream s;
                s << "?ZOP_" << std::nouppercase << std::hex << (int)zop;
                return s.str();
            }
            }
        }
        if (sop == 0x16) {
            // EX b,[c] — atomic exchange
            std::ostringstream s;
            s << "EX " << regname(b) << ", [" << (c == 0x3E ? hex32(limm) : regname(c)) << "]";
            return s.str();
        }
        // Other SOP sub-ops (ASL/ASR/LSR/ROR single, SEXB/SEXW/EXTB/EXTW, ABS, NOT, RLC/RRC)
        static const char *sop_names[] = {
            "ASL","ASR","LSR","ROR","RRC","SEXB","SEXW","EXTB","EXTW","ABS","NOT","RLC"
        };
        if (sop < 12) {
            std::ostringstream s;
            bool F = f32_F(op);
            s << sop_names[sop];
            if (F) s << ".F";
            s << " " << regname(b) << ", " << (c == 0x3E ? hex32(limm) : regname(c));
            return s.str();
        }
        std::ostringstream s;
        s << "?SOP04_" << std::nouppercase << std::hex << (int)sop;
        return s.str();
    }

    // General ALU
    const char *mnem = alu32_mnem(sub);
    if (!mnem) {
        std::ostringstream s;
        s << "?ALU_" << std::nouppercase << std::hex << (int)sub;
        return s.str();
    }

    std::ostringstream s;
    s << mnem;
    if (F) s << ".F";
    s << " ";

    // Operand format p:
    //   0: reg, reg, reg  (a = b op c)
    //   1: reg, reg, u6   (a = b op u6)
    //   2: reg, reg, s12  (b op= s12, no a field)
    //   3: reg, reg, reg  conditional (cc field active)
    bool isUnary = (sub >= 0x28 && sub <= 0x2F) || sub == 0x38 || sub == 0x39
                || sub == 0x3A || sub == 0x3B || sub == 0x3C || sub == 0x3D
                || sub == 0x3E || sub == 0x3F;
    bool noA = (sub == 0x0B || sub == 0x0C || sub == 0x0D); // TST, CMP, RCMP

    if (noA) {
        // CMP/TST: no destination
        if (p == 0) s << regname(b) << ", " << (c==0x3E ? hex32(limm) : regname(c));
        else if (p == 1) s << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << f32_u6(op);
        else s << regname(b) << ", " << imm_s(f32_s12(op));
    } else if (isUnary) {
        s << regname(b) << ", " << (c==0x3E ? hex32(limm) : regname(c));
    } else {
        if (p == 0) {
            // a = b OP c  — show all three operands
            std::string cs = (c == 0x3E) ? hex32(limm) : regname(c);
            s << regname(a) << " <- " << regname(b) << ", " << cs;
        } else if (p == 1) {
            s << regname(a) << " <- " << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << f32_u6(op);
        } else if (p == 2) {
            s << regname(b) << ", " << imm_s(f32_s12(op));
        } else { // p == 3 (conditional)
            uint8_t cc = f32_cc(op);
            s << cc_name(cc) << " " << regname(b) << ", " << (c==0x3E ? hex32(limm) : regname(c));
        }
    }
    return s.str();
}

// -----------------------------------------------------------------------
// Group 0x05 — DSP / shift / extended arithmetic
//
// Sub-opcode layout (bits [21:16]) and operand p-field identical to group 0x04.
// Mnemonics from MAME arcompact_common.h and arcompactdasm source.
// -----------------------------------------------------------------------
static std::string dis32_ext05(uint32_t op, uint32_t /*pc*/, uint32_t limm)
{
    uint8_t sub = (uint8_t)((op >> 16) & 0x3F);
    uint8_t b   = f32_breg(op);
    uint8_t c   = f32_creg(op);
    uint8_t a   = f32_areg(op);
    bool    F   = f32_F(op);
    uint8_t p   = f32_p(op);

    // Helper: build "mnem[.F] a <- b, src2" or "mnem[.F] b, src2" (p=2) strings
    // for the standard shift/DSP two-source ops.
    auto fmt_shift = [&](const char *mnem) -> std::string {
        std::ostringstream s;
        s << mnem;
        if (F) s << ".F";
        s << " ";
        if (p == 0x00) {
            std::string cs = (c == 0x3E) ? hex32(limm) : regname(c);
            s << regname(a) << " <- " << regname(b) << ", " << cs;
        } else if (p == 0x01) {
            s << regname(a) << " <- " << regname(b)
              << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2)
              << std::hex << f32_u6(op);
        } else if (p == 0x02) {
            // s12 form: destination is b (no separate a field)
            s << regname(b) << ", " << imm_s(f32_s12(op));
        } else { // p == 3 conditional
            uint8_t cc = f32_cc(op);
            bool imm   = (op >> 5) & 1;
            s << cc_name(cc) << " " << regname(b) << ", ";
            if (imm) s << "0x" << std::nouppercase << std::setfill('0') << std::setw(2)
                       << std::hex << f32_u6(op);
            else     s << ((c == 0x3E) ? hex32(limm) : regname(c));
        }
        return s.str();
    };

    switch (sub) {
    case 0x00: return fmt_shift("ASL");
    case 0x01: return fmt_shift("LSR");
    case 0x02: return fmt_shift("ASR");
    case 0x03: return fmt_shift("ROR");
    case 0x04: return fmt_shift("MUL64");
    case 0x05: return fmt_shift("MULU64");
    case 0x06: return fmt_shift("ADDS");
    case 0x07: return fmt_shift("SUBS");
    case 0x08: return fmt_shift("DIVAW");
    case 0x0A: return fmt_shift("ASLS");
    case 0x0B: return fmt_shift("ASRS");
    case 0x28: return fmt_shift("ADDSDW");
    case 0x29: return fmt_shift("SUBSDW");
    case 0x2F: {
        // Single-operand sub-group; sop in bits [5:0]
        uint8_t sop  = (uint8_t)(op & 0x3F);
        uint32_t src = (p == 0x01) ? f32_u6(op) : ((c == 0x3E) ? limm : 0);
        std::string csrc = (p == 0x01)
            ? ("0x" + [&]{ std::ostringstream t; t << std::nouppercase << std::hex << src; return t.str(); }())
            : ((c == 0x3E) ? hex32(limm) : regname(c));
        static const char *sop_names[] = {
            "SWAP","NORM","SAT16","RND16","ABSSW","ABSS","NEGS","NEGSW"
        };
        const char *mn = (sop < 8) ? sop_names[sop] : nullptr;
        std::ostringstream s;
        if (mn) s << mn; else s << "?SOP05_" << std::hex << (int)sop;
        if (F) s << ".F";
        s << " " << regname(b) << ", " << csrc;
        return s.str();
    }
    default: {
        std::ostringstream s;
        s << "?EXT05_" << std::nouppercase << std::hex << (int)sub;
        return s.str();
    }
    }
}

// -----------------------------------------------------------------------
// 16-bit disassemblers
// -----------------------------------------------------------------------

// Group 0x0C: LD_S a,[b,c] / LDB_S / LDW_S / ADD_S (3-reg)
static std::string dis16_0c(uint16_t op)
{
    uint8_t i = (op >> 3) & 3;
    uint8_t b = f16_breg(op);
    uint8_t c = f16_creg(op);
    uint8_t a = f16_areg(op);
    switch (i) {
    case 0: { std::ostringstream s; s << "LD_S "  << regname(a) << ", [" << regname(b) << ", " << regname(c) << "]"; return s.str(); }
    case 1: { std::ostringstream s; s << "LDB_S " << regname(a) << ", [" << regname(b) << ", " << regname(c) << "]"; return s.str(); }
    case 2: { std::ostringstream s; s << "LDW_S " << regname(a) << ", [" << regname(b) << ", " << regname(c) << "]"; return s.str(); }
    case 3: { std::ostringstream s; s << "ADD_S " << regname(a) << " <- " << regname(b) << ", " << regname(c); return s.str(); }
    }
    return "?0C";
}

// Group 0x0D: ADD_S/SUB_S/ASL_S/ASR_S c,b,u3
//
// Encoding:  0110 1bbb ccc? ?uuu
//   sub-op = bits[4:3]  (MAME: (op & 0x0018) >> 3)
//     00 → ADD_S c,b,u3    0110 1bbb ccc0 0uuu
//     01 → SUB_S c,b,u3    0110 1bbb ccc0 1uuu
//     10 → ASL_S c,b,u3    0110 1bbb ccc1 0uuu
//     11 → ASR_S c,b,u3    0110 1bbb ccc1 1uuu
//
// MAME handle0d_helper_dasm format:
//   "%s %s <- [%s, 0x%02x]"  (creg as dest, breg+u as addr-like operand)
// i.e.  "ADD_S r3 <- [r3, 0x01]"
static std::string dis16_0d(uint16_t op)
{
    uint8_t i  = (op >> 3) & 3;   // bits[4:3] — MAME: (op & 0x0018) >> 3
    uint8_t b  = f16_breg(op);
    uint8_t c  = f16_creg(op);
    uint32_t u3 = op & 7;
    std::ostringstream s;
    switch (i) {
    case 0: s << "ADD_S " << regname(c) << " <- [" << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u3 << "]"; break;
    case 1: s << "SUB_S " << regname(c) << " <- [" << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u3 << "]"; break;
    case 2: s << "ASL_S " << regname(c) << " <- [" << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u3 << "]"; break;
    case 3: s << "ASR_S " << regname(c) << " <- [" << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u3 << "]"; break;
    default: return "?0D";
    }
    return s.str();
}

// Group 0x0E: h-register ops — ADD_S/MOV_S/CMP_S/MOV_S-reverse, J_S/JL_S/NOP_S
//
// Encoding:  0111 0bbb hhh? ?HHH
//   h field (6-bit full reg): h = ((op&7)<<3) | ((op>>5)&7)  — per MAME group_0e_get_h()
//   b-reg: bits[10:8] compact-expanded
//   sub-op = bits[4:3] (MAME: (op & 0x0018) >> 3):
//     00: ADD_S b,b,h   — 0111 0bbb hhh0 0HHH
//     01: MOV_S b,h     — 0111 0bbb hhh0 1HHH
//     10: CMP_S b,h     — 0111 0bbb hhh1 0HHH
//     11: MOV_S h,b     — 0111 0bbb hhh1 1HHH
//        (sub=11 also encodes J_S/JL_S/NOP_S — those are dispatched via the
//         subinstr2=(op&0xe0)>>5 field within sub=00 of group 0x0F, which is
//         the ADJACENT group 0x0F, NOT group 0x0E)
static std::string dis16_0e(uint16_t op, uint32_t pc, uint32_t limm)
{
    uint8_t sub  = (uint8_t)((op >> 3) & 3);   // bits[4:3] — MAME: (op & 0x0018) >> 3
    uint8_t b    = expand16((op >> 8) & 7);     // b-reg bits[10:8]
    // h-register: h = ((op&7)<<3) | ((op>>5)&7)  — MAME group_0e_get_h()
    uint8_t h    = (uint8_t)(((op & 7) << 3) | ((op >> 5) & 7));
    (void)pc;
    std::ostringstream s;
    switch (sub) {
    case 0: s << "ADD_S " << regname(b) << " <- " << (h==0x3E ? hex32(limm) : regname(h)); break;
    case 1: s << "MOV_S " << regname(b) << " <- " << (h==0x3E ? hex32(limm) : regname(h)); break;
    case 2: s << "CMP_S " << regname(b) << ", "   << (h==0x3E ? hex32(limm) : regname(h)); break;
    case 3:
        // Group 0x0E sub=3: MOV_S h,b  (0111 0bbb hhh1 1HHH)
        // J_S/JL_S/NOP_S etc. are group 0x0F (0111 1...), not 0x0E.
        s << "MOV_S " << (h==0x3E ? hex32(limm) : regname(h)) << " <- " << regname(b);
        break;
    }
    return s.str();
}

// Group 0x0F: general compact SOPs and misc
//
// MAME: subinstr = op & 0x01f (bits[4:0])
//   0x00: SOP — sub2 = (op & 0x00e0) >> 5  (bits[7:5])
//     sub2=0: J_S [b]           0111 1bbb 0000 0000
//     sub2=1: J_S.D [b]         0111 1bbb 0010 0000
//     sub2=2: JL_S [b]          0111 1bbb 0100 0000
//     sub2=3: JL_S.D [b]        0111 1bbb 0110 0000
//     sub2=6: SUB_S.NE b,b,b    0111 1bbb 1100 0000
//     sub2=7: ZOPs (NOP_S etc.) via bits[10:8]
//   0x02: SUB_S b,b,c
//   0x04: AND_S b,b,c
//   0x05: OR_S  b,b,c
//   0x06: BIC_S b,b,c
//   0x07: XOR_S b,b,c
//   0x0B: TST_S b,c
//   0x0C: MUL64_S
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
//   0x18: ASL_S b,b,c (multi-bit)
//   0x19: LSR_S b,b,c
//   0x1A: ASR_S b,b,c
//   0x1B: ASL_S b,c (single)
//   0x1C: ASR_S b,c (single)
//   0x1D: LSR_S b,c (single)
//   0x1E: TRAP_S u6
//   0x1F: BRK_S
static std::string dis16_0f(uint16_t op)
{
    uint8_t b    = expand16((op >> 8) & 7); // b-reg bits[10:8]
    uint8_t c    = expand16((op >> 5) & 7); // c-reg bits[7:5]
    uint8_t braw = (op >> 8) & 7;           // unexpanded b, for ZOP dispatch
    uint8_t sub  = (uint8_t)(op & 0x1F);

    switch (sub) {
    case 0x00: { // SOPs — sub2 = bits[7:5]
        uint8_t sub2 = (op >> 5) & 7;
        switch (sub2) {
        case 0: { std::ostringstream s; s << "J_S [" << regname(b) << "]"; return s.str(); }
        case 1: { std::ostringstream s; s << "J_S.D [" << regname(b) << "]"; return s.str(); }
        case 2: { std::ostringstream s; s << "JL_S " << regname(b); return s.str(); }
        case 3: { std::ostringstream s; s << "JL_S.D " << regname(b); return s.str(); }
        case 6: { std::ostringstream s; s << "SUB_S.NE " << regname(b) << " <- 0"; return s.str(); }
        case 7: { // ZOPs — keyed by braw (bits[10:8])
            switch (braw) {
            case 0: return "NOP_S";
            case 1: return "UNIMP_S";
            case 4: return "JEQ_S [blink]";
            case 5: return "JNE_S [blink]";
            case 6: return "J_S [blink]";
            case 7: return "J_S.D [blink]";
            default: { std::ostringstream s; s << "?0F_ZOP_" << (int)braw; return s.str(); }
            }
        }
        default: { std::ostringstream s; s << "?0F_SOP_" << (int)sub2; return s.str(); }
        }
    }
    case 0x02: { std::ostringstream s; s << "SUB_S "  << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x04: { std::ostringstream s; s << "AND_S "  << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x05: { std::ostringstream s; s << "OR_S "   << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x06: { std::ostringstream s; s << "BIC_S "  << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x07: { std::ostringstream s; s << "XOR_S "  << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x0B: { std::ostringstream s; s << "TST_S "  << regname(b) << ", "   << regname(c); return s.str(); }
    case 0x0C: { std::ostringstream s; s << "MUL64_S " << regname(b) << ", " << regname(c); return s.str(); }
    case 0x0D: { std::ostringstream s; s << "SEXB_S " << regname(b) << ", " << regname(c); return s.str(); }
    case 0x0E: { std::ostringstream s; s << "SEXW_S " << regname(b) << ", " << regname(c); return s.str(); }
    case 0x0F: { std::ostringstream s; s << "EXTB_S " << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x10: { std::ostringstream s; s << "EXTW_S " << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x11: { std::ostringstream s; s << "ABS_S "  << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x12: { std::ostringstream s; s << "NOT_S "  << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x13: { std::ostringstream s; s << "NEG_S "  << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x14: { std::ostringstream s; s << "ADD1_S " << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x15: { std::ostringstream s; s << "ADD2_S " << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x16: { std::ostringstream s; s << "ADD3_S " << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x18: { std::ostringstream s; s << "ASL_S "  << regname(b) << ", " << regname(c); return s.str(); }
    case 0x19: { std::ostringstream s; s << "LSR_S "  << regname(b) << ", " << regname(c); return s.str(); }
    case 0x1A: { std::ostringstream s; s << "ASR_S "  << regname(b) << ", " << regname(c); return s.str(); }
    case 0x1B: { std::ostringstream s; s << "ASL1_S " << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x1C: { std::ostringstream s; s << "ASR1_S " << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x1D: { std::ostringstream s; s << "LSR1_S " << regname(b) << " <- " << regname(c); return s.str(); }
    case 0x1E: {
        uint32_t u6 = (op >> 5) & 0x3F;
        std::ostringstream s; s << "TRAP_S 0x" << std::nouppercase << std::hex << u6; return s.str();
    }
    case 0x1F: return "BRK_S";
    default:   { std::ostringstream s; s << "?0F_0x" << std::nouppercase << std::hex << (int)sub; return s.str(); }
    }
}

// Group 0x10: LD_S c, [b, u7*4]  — 32-bit word load, offset in bits[6:0] *4
// Group 0x11: LDB_S c, [b, u5]  — byte load, offset in bits[4:0]
//
// Encoding for 0x10:  bits[15:11]=10000, bits[10:8]=b, bits[7:5]=c, bits[4:0]=u5 (offset/4)
// Encoding for 0x11:  bits[15:11]=10001, bits[10:8]=b, bits[7:5]=c, bits[4:0]=u5 (byte offset)
static std::string dis16_10(uint16_t op)
{
    uint8_t  b   = expand16((op >> 8) & 7);
    uint8_t  c   = expand16((op >> 5) & 7);
    uint32_t u5  = op & 0x1F;
    std::ostringstream s;
    s << "LD_S " << regname(c) << ", [" << regname(b) << ", 0x"
      << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << (u5 << 2) << "]";
    return s.str();
}

static std::string dis16_11(uint16_t op)
{
    uint8_t  b   = expand16((op >> 8) & 7);
    uint8_t  c   = expand16((op >> 5) & 7);
    uint32_t u5  = op & 0x1F;
    std::ostringstream s;
    s << "LDB_S " << regname(c) << ", [" << regname(b) << ", 0x"
      << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u5 << "]";
    return s.str();
}

// Groups 0x12-0x16: compact LD/ST with b,c,u5 offset
//
// MAME group -> mnemonic (bits[15:11] = group):
//   0x12  1001 0bbb cccu uuuu  LDW_S  c,[b,u6]   offset = u5 << 1
//   0x13  1001 1bbb cccu uuuu  LDW_S.X c,[b,u6]  offset = u5 << 1
//   0x14  1010 0bbb cccu uuuu  ST_S   c,[b,u7]   offset = u5 << 2  (store)
//   0x15  1010 1bbb cccu uuuu  STB_S  c,[b,u5]   offset = u5       (store)
//   0x16  1011 0bbb cccu uuuu  STW_S  c,[b,u6]   offset = u5 << 1  (store)
//
// Groups 0x10/0x11 are handled by dis16_10/dis16_11 above.
static std::string dis16_12to16(uint16_t op, uint8_t grp)
{
    uint8_t  b  = f16_breg(op);
    uint8_t  c  = f16_creg(op);
    uint32_t u5 = op & 0x1F;
    std::ostringstream s;
    switch (grp) {
    case 0x12: // LDW_S c,[b,u6]
        s << "LDW_S " << regname(c) << ", [" << regname(b) << ", 0x"
          << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << (u5 << 1) << "]";
        break;
    case 0x13: // LDW_S.X c,[b,u6]
        s << "LDW_S.X " << regname(c) << ", [" << regname(b) << ", 0x"
          << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << (u5 << 1) << "]";
        break;
    case 0x14: // ST_S c,[b,u7]
        s << "ST_S [" << regname(b) << ", 0x"
          << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << (u5 << 2)
          << "], " << regname(c);
        break;
    case 0x15: // STB_S c,[b,u5]
        s << "STB_S [" << regname(b) << ", 0x"
          << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u5
          << "], " << regname(c);
        break;
    case 0x16: // STW_S c,[b,u6]
        s << "STW_S [" << regname(b) << ", 0x"
          << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << (u5 << 1)
          << "], " << regname(c);
        break;
    default:
        s << "?LD16_" << std::nouppercase << std::hex << (int)grp;
        break;
    }
    return s.str();
}

// Group 0x17: shift/sub/bit operations b,b,u5
//
// Encoding: 1011 1bbb sss uuuuu  (bits[15:11] = 10111 = 0x17)
//   sub = bits[7:5]:
//     000 -> ASL_S  b,b,u5    "ASL_S  b, 0xUU"
//     001 -> LSR_S  b,b,u5    "LSR_S  b, 0xUU"
//     010 -> ASR_S  b,b,u5    "ASR_S  b, 0xUU"
//     011 -> SUB_S  b,b,u5    "SUB_S  b, 0xUU"
//     100 -> BSET_S b,b,u5    "BSET_S b, 0xUU"
//     101 -> BCLR_S b,b,u5    "BCLR_S b, 0xUU"
//     110 -> BMSK_S b,b,u5    "BSMK_S b, 0xUU"  (MAME spells it "BSMK_S")
//     111 -> BTST_S b,u5      "BTST_S b, 0xUU"
//
// MAME handle_l7_0x_helper_dasm format: "%s %s, 0x%02x"
static std::string dis16_17(uint16_t op)
{
    uint8_t  sub = (op >> 5) & 7;    // bits[7:5]
    uint8_t  b   = f16_breg(op);
    uint32_t u5  = op & 0x1F;
    std::ostringstream s;
    switch (sub) {
    case 0: s << "ASL_S "  << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u5; break;
    case 1: s << "LSR_S "  << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u5; break;
    case 2: s << "ASR_S "  << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u5; break;
    case 3: s << "SUB_S "  << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u5; break;
    case 4: s << "BSET_S " << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u5; break;
    case 5: s << "BCLR_S " << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u5; break;
    case 6: s << "BSMK_S " << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u5; break;
    case 7: s << "BTST_S " << regname(b) << ", 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u5; break;
    default: s << "?17"; break;
    }
    return s.str();
}

// Group 0x18: SP-relative load/store/add + PUSH_S/POP_S
//
// MAME: subinstr = (op & 0x00e0) >> 5  (bits[7:5])
//   0: LD_S  b,[sp,u7]   1100 0bbb 000u uuuu
//   1: LDB_S b,[sp,u7]   1100 0bbb 001u uuuu  (u5*4 even for bytes — hardware quirk)
//   2: ST_S  b,[sp,u7]   1100 0bbb 010u uuuu
//   3: STB_S b,[sp,u7]   1100 0bbb 011u uuuu
//   4: ADD_S b,sp,u7     1100 0bbb 100u uuuu
//   5: ADD/SUB sp,sp     braw=0→ADD, braw=1→SUB
//   6: POP_S  — bits[4:0]=0x01→b, 0x11→[blink]
//   7: PUSH_S — bits[4:0]=0x01→b, 0x11→[blink]
static std::string dis16_18(uint16_t op)
{
    uint8_t  sub  = (op >> 5) & 7;   // bits[7:5]
    uint8_t  b    = expand16((op >> 8) & 7);
    uint8_t  braw = (op >> 8) & 7;
    uint32_t u5   = op & 0x1F;

    std::ostringstream s;
    switch (sub) {
    case 0: s << "LD_S "  << regname(b) << " <- [SP, 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << (u5<<2) << "]"; break;
    case 1: s << "LDB_S " << regname(b) << " <- [SP, 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << (u5<<2) << "]"; break;
    case 2: s << "ST_S "  << regname(b) << " -> [SP, 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << (u5<<2) << "]"; break;
    case 3: s << "STB_S " << regname(b) << " -> [SP, 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << (u5<<2) << "]"; break;
    case 4: s << "ADD_S " << regname(b) << ", SP, 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << (u5<<2); break;
    case 5:
        if (braw == 0) s << "ADD_S SP, SP, 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << (u5<<2);
        else           s << "SUB_S SP, SP, 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << (u5<<2);
        break;
    case 6: { // POP_S
        bool blink = ((op & 0x1F) == 0x11);
        s << "POP_S " << (blink ? "[BLINK]" : regname(b));
        break;
    }
    case 7: { // PUSH_S
        bool blink = ((op & 0x1F) == 0x11);
        s << "PUSH_S " << (blink ? "[BLINK]" : regname(b));
        break;
    }
    }
    return s.str();
}

// Group 0x19: GP-relative loads/add
//
// Encoding: 1100 1XXs ssss ssss  where XX = bits[10:9] selects variant:
//   bits[10:9]=00  (sub=0): LD_S  r0,[gp,s11]  — s9 sign-extended << 2
//   bits[10:9]=01  (sub=1): LDB_S r0,[gp,s9]   — s9 sign-extended, no scale
//   bits[10:9]=10  (sub=2): LDW_S r0,[gp,s10]  — s9 sign-extended << 1
//   bits[10:9]=11  (sub=3): ADD_S r0,gp,s11    — s9 sign-extended << 2
//
// MAME handle19_0x_helper_dasm: s = common16_get_s9(op) = sext(op,9); s <<= shift.
// Format: "LD_S r0, [GP, 0x%03x]" or "ADD_S r0, GP, 0x%03x"
//
// BUG FIXED: was using (op>>8)&7 (includes bit8 which is part of the offset!)
//            now correctly uses (op>>9)&3 (bits[10:9] only).
// BUG FIXED: case order was ADD/LD/LDB/LDW; correct order is LD/LDB/LDW/ADD.
static std::string dis16_19(uint16_t op, uint32_t /*pc*/)
{
    // sub = bits[10:9] of the halfword
    uint8_t sub = static_cast<uint8_t>((op >> 9) & 3);
    // s9 = sign-extend low 9 bits of op (MAME common16_get_s9)
    int32_t s9  = sext(op & 0x1FFu, 9);
    std::ostringstream s;
    switch (sub) {
    case 0: // LD_S r0,[gp,s11]  — s9 << 2
        s << "LD_S r0, [GP, 0x" << std::nouppercase << std::setfill('0') << std::setw(3)
          << std::hex << (uint32_t)(s9 << 2) << "]";
        break;
    case 1: // LDB_S r0,[gp,s9]  — no scale
        s << "LDB_S r0, [GP, 0x" << std::nouppercase << std::setfill('0') << std::setw(3)
          << std::hex << (uint32_t)s9 << "]";
        break;
    case 2: // LDW_S r0,[gp,s10]  — s9 << 1
        s << "LDW_S r0, [GP, 0x" << std::nouppercase << std::setfill('0') << std::setw(3)
          << std::hex << (uint32_t)(s9 << 1) << "]";
        break;
    case 3: // ADD_S r0,gp,s11  — s9 << 2, no brackets
        s << "ADD_S r0, GP, 0x" << std::nouppercase << std::setfill('0') << std::setw(3)
          << std::hex << (uint32_t)(s9 << 2);
        break;
    }
    return s.str();
}

// Group 0x1A: LD_S b,[pcl,u10]
// NOTE: MAME's disassembler (arcompactdasm_ops_16bit.cpp dasm_LD_S_b_pcl_u10) outputs
// "MOV_S %s, [PCL, 0x%03x]" (not LD_S) — match it for trace comparison purposes.
static std::string dis16_1a(uint16_t op, uint32_t pc)
{
    uint8_t b  = f16_breg(op);
    uint32_t u = (op & 0xFF) << 2;
    (void)pc;
    std::ostringstream s;
    s << "MOV_S " << regname(b) << ", [PCL, 0x" << std::nouppercase << std::setfill('0') << std::setw(3) << std::hex << u << "]";
    return s.str();
}

// Group 0x1B: MOV_S b,u8
static std::string dis16_1b(uint16_t op, uint32_t pc)
{
    (void)pc;
    uint8_t b = f16_breg(op);
    uint32_t u8 = op & 0xFF;
    std::ostringstream s;
    s << "MOV_S " << regname(b) << " <- 0x" << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u8;
    return s.str();
}

// Group 0x1C: ADD_S b,b,u7 / CMP_S b,u7
//
// Encoding:  1110 0bbb ?uuu uuuu  (bits[15:11] = 11100 = 0x1C)
//   sub-op = bit[7]  (MAME: (op & 0x0080) >> 7)
//     0 -> ADD_S b,b,u7  "ADD_S b <- b, 0xUU"  (1110 0bbb 0uuu uuuu)
//     1 -> CMP_S b,u7    "CMP_S b, 0xUU"        (1110 0bbb 1uuu uuuu)
//
// u7 = bits[6:0]  (MAME common16_get_u7)
static std::string dis16_1c(uint16_t op)
{
    uint8_t  sub = (op >> 7) & 1;          // bit[7] — MAME: (op & 0x0080) >> 7
    uint8_t  b   = f16_breg(op);
    uint32_t u7  = op & 0x7F;
    std::ostringstream s;
    switch (sub) {
    case 0: s << "ADD_S " << regname(b) << " <- " << regname(b) << ", 0x"
              << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u7; break;
    case 1: s << "CMP_S " << regname(b) << ", 0x"
              << std::nouppercase << std::setfill('0') << std::setw(2) << std::hex << u7; break;
    default: return "?1C";
    }
    return s.str();
}

// Group 0x1D: BREQ_S / BRNE_S b,0,s8
static std::string dis16_1d(uint16_t op, uint32_t pc)
{
    bool ne  = (op >> 7) & 1;
    uint8_t b = f16_breg(op);
    int32_t disp = sext(op & 0x7F, 7) << 1;
    uint32_t target = (pc & ~3u) + (uint32_t)disp;
    std::ostringstream s;
    s << (ne ? "BRNE_S " : "BREQ_S ") << regname(b) << ", 0 to " << hex32(target);
    return s.str();
}

// Group 0x1E: B_S / BEQ_S / BNE_S / Bcc_S
static std::string dis16_1e(uint16_t op, uint32_t pc)
{
    uint8_t sub = (op >> 9) & 3;
    if (sub == 0) { // Unconditional B_S s10
        int32_t disp = sext(op & 0x1FF, 9) << 1;
        uint32_t target = (pc & ~3u) + (uint32_t)disp;
        std::ostringstream s;
        s << "B_S " << hex32(target);
        return s.str();
    }
    if (sub == 1) { // BEQ_S s10
        int32_t disp = sext(op & 0x1FF, 9) << 1;
        uint32_t target = (pc & ~3u) + (uint32_t)disp;
        std::ostringstream s;
        s << "BEQ_S " << hex32(target);
        return s.str();
    }
    if (sub == 2) { // BNE_S s10
        int32_t disp = sext(op & 0x1FF, 9) << 1;
        uint32_t target = (pc & ~3u) + (uint32_t)disp;
        std::ostringstream s;
        s << "BNE_S " << hex32(target);
        return s.str();
    }
    // sub == 3: Bcc_S s7 with cc in bits [8:6]
    uint8_t cc = (op >> 6) & 7;
    int32_t disp = sext(op & 0x3F, 6) << 1;
    uint32_t target = (pc & ~3u) + (uint32_t)disp;
    static const char *cc7[] = {"BEQ_S","BNE_S","BGT_S","BGE_S","BLT_S","BLE_S","BHI_S","BLS_S"};
    std::ostringstream s;
    s << cc7[cc] << " " << hex32(target);
    return s.str();
}

// Group 0x1F: BL_S s13
static std::string dis16_1f(uint16_t op, uint32_t pc)
{
    // BL_S s13: offset = sext(op[10:0], 11) * 4  (11-bit signed, word-aligned)
    // MAME: int s = op & 0x07ff; s = util::sext(s, 11); target = (pc&~3) + s*4
    int32_t disp = sext(op & 0x7FF, 11) << 2;  // was wrong: 0x3FF (10-bit) → must be 0x7FF (11-bit)
    uint32_t target = (pc & ~3u) + (uint32_t)disp;
    std::ostringstream s;
    s << "BL_S " << hex32(target);
    return s.str();
}

} // anonymous namespace

// -----------------------------------------------------------------------
// Public entry point
// -----------------------------------------------------------------------

std::string ArcDisasm::disassemble(uint32_t pc, ReadFn reader, void *ctx, int *outSize)
{
    uint16_t hw0 = reader(pc, ctx);
    uint8_t  grp = (hw0 >> 11) & 0x1F;

    if (grp < 0x0C) {
        // 32-bit instruction
        uint16_t hw1 = reader(pc + 2, ctx);
        uint32_t op  = ((uint32_t)hw0 << 16) | hw1;

        // Check for LIMM (either b or c == 0x3E)
        uint8_t breg = f32_breg(op);
        uint8_t creg = f32_creg(op);
        uint32_t limm = 0;
        int insSize = 4;
        if (breg == 0x3E || creg == 0x3E) {
            limm = ((uint32_t)reader(pc + 4, ctx) << 16) | reader(pc + 6, ctx);
            insSize = 8;
        }

        if (outSize) *outSize = insSize;

        switch (grp) {
        case 0x00: return dis32_B(op, pc);
        case 0x01: return dis32_BL(op, pc);
        case 0x02: return dis32_LD(op, pc);
        case 0x03: return dis32_ST(op, pc);
        case 0x04: return dis32_ALU(op, pc, limm);
        case 0x05: return dis32_ext05(op, pc, limm);
        default: {
            std::ostringstream s;
            s << "?OP32_" << std::nouppercase << std::hex << (int)grp
              << " 0x" << std::setfill('0') << std::setw(8) << op;
            return s.str();
        }
        }
    }

    // 16-bit instruction
    uint32_t limm16 = 0;
    int ins16Size = 2;
    // LIMM is only possible in group 0x0E when it's a h-reg op (sub != 3, i.e. not MOV_S h,b)
    // and the h field == 0x3E. h = ((hw0&7)<<3)|((hw0>>5)&7) per MAME group_0e_get_h().
    if (grp == 0x0E) {
        uint8_t sub0e = (hw0 >> 3) & 3;
        if (sub0e != 3) { // sub=3 is MOV_S h,b which never has LIMM
            uint8_t h = (uint8_t)(((hw0 & 7) << 3) | ((hw0 >> 5) & 7));
            if (h == 0x3E) {
                limm16 = ((uint32_t)reader(pc + 2, ctx) << 16) | reader(pc + 4, ctx);
                ins16Size = 6;
            }
        }
    }
    if (outSize) *outSize = ins16Size;

    switch (grp) {
    case 0x0C: return dis16_0c(hw0);
    case 0x0D: return dis16_0d(hw0);
    case 0x0E: return dis16_0e(hw0, pc, limm16);
    case 0x0F: return dis16_0f(hw0);
    case 0x10: return dis16_10(hw0);
    case 0x11: return dis16_11(hw0);
    case 0x12: case 0x13: case 0x14: case 0x15: case 0x16:
        return dis16_12to16(hw0, grp);
    case 0x17: return dis16_17(hw0);
    case 0x18: return dis16_18(hw0);
    case 0x19: return dis16_19(hw0, pc);
    case 0x1A: return dis16_1a(hw0, pc);
    case 0x1B: return dis16_1b(hw0, pc);
    case 0x1C: return dis16_1c(hw0);
    case 0x1D: return dis16_1d(hw0, pc);
    case 0x1E: return dis16_1e(hw0, pc);
    case 0x1F: return dis16_1f(hw0, pc);
    default: {
        std::ostringstream s;
        s << "?OP16_" << std::nouppercase << std::hex << (int)grp
          << " 0x" << std::setfill('0') << std::setw(4) << hw0;
        return s.str();
    }
    }
}
