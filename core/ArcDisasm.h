#ifndef ARCDISASM_H
#define ARCDISASM_H

// ---------------------------------------------------------------------------
// ArcDisasm — ARCompact (ARCtangent-A5) disassembler
//
// Produces mnemonic strings in the exact format used by MAME's arcompact
// disassembler so that LeapPCX trace files can be diff'd directly against
// MAME traces.
//
// Usage:
//   // Supply a simple read callback; the disassembler calls it for each
//   // halfword it needs (up to 4 halfwords = 8 bytes for LIMM instructions).
//   ArcDisasm::ReadFn reader = [](uint32_t addr, void *ctx) -> uint16_t { ... };
//   std::string line = ArcDisasm::disassemble(pc, reader, ctx);
//   // line is e.g.  "MOV_S r13 <- 0x01808f58"
//
// No Qt dependency; plain C++11 and <cstdint>/<string>/<sstream>.
// ---------------------------------------------------------------------------

#include <cstdint>
#include <string>

namespace ArcDisasm {

// Callback: returns the 16-bit halfword at 'addr'.
typedef uint16_t (*ReadFn)(uint32_t addr, void *ctx);

// Disassemble one instruction at 'pc'.
// Returns the mnemonic string (no address prefix — caller adds that).
// 'outSize' (optional) receives the instruction size in bytes (2, 4, or 8).
std::string disassemble(uint32_t pc, ReadFn reader, void *ctx,
                        int *outSize = 0);

} // namespace ArcDisasm

#endif // ARCDISASM_H
