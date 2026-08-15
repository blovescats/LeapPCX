#include "Bus.h"
#include "Audio.h"
#include "Ppu.h"
#include <cstring>

// ---------------------------------------------------------------------------
// MMIO handlers — Audio
//
// Audio MMIO lives at 0x01804000–0x01804FFF (4 KB window, only lower 1 KB
// is documented; upper 3 KB mirror or open-bus — treat as the same region
// for now and let Audio::readReg / writeReg handle the offset arithmetic).
// ---------------------------------------------------------------------------

static uint8_t audio_read(uint32_t addr, void *ctx)
{
    Audio *audio = static_cast<Audio *>(ctx);
    return audio->readReg(addr - 0x01804000u);
}

static void audio_write(uint32_t addr, uint8_t val, void *ctx)
{
    Audio *audio = static_cast<Audio *>(ctx);
    audio->writeReg(addr - 0x01804000u, val);
}

// ---------------------------------------------------------------------------
// MMIO handlers — LCD controller (0x0180'8084 – 0x0180'809B)
//
// The hardware exposes 7 32-bit registers (offsets 0-6).  Bus::read8/write8
// compose/decompose 32-bit accesses into bytes, so these handlers rebuild the
// 32-bit word from four successive byte reads and latch byte-writes into a
// small accumulator before forwarding the complete word to Ppu::lcdRead /
// lcdWrite.
//
// Implementation strategy (keeps Bus as the primitive):
//   - read: reconstruct the 32-bit register from the word offset and forward
//     it byte-by-byte.  We compute (addr - base) / 4 to get the word offset,
//     then shift the 32-bit result right by the byte lane.
//   - write: accumulate four bytes before calling lcdWrite.  We store the
//     partial word inside a 28-byte shadow array (7 registers × 4 bytes) in a
//     static inside the write handler, flushing on the last byte (lane 3).
//
// This is the cleanest approach that requires no changes to Bus::read8.
// ---------------------------------------------------------------------------

struct LcdMmioCtx
{
    Ppu     *ppu;
    uint32_t shadow[7];   // write accumulator, one uint32 per register
};

static uint8_t lcd_read(uint32_t addr, void *ctx)
{
    LcdMmioCtx *c   = static_cast<LcdMmioCtx *>(ctx);
    uint32_t offset  = (addr - 0x01808084u) >> 2;  // word index
    uint32_t lane    = (addr - 0x01808084u) & 3u;   // byte within word (LE)
    uint32_t word    = c->ppu->lcdRead(offset);
    return static_cast<uint8_t>(word >> (lane * 8u));
}

static void lcd_write(uint32_t addr, uint8_t val, void *ctx)
{
    LcdMmioCtx *c   = static_cast<LcdMmioCtx *>(ctx);
    uint32_t offset  = (addr - 0x01808084u) >> 2;
    uint32_t lane    = (addr - 0x01808084u) & 3u;

    // Merge byte into shadow register.
    uint32_t &shadow = c->shadow[offset];
    shadow = (shadow & ~(0xFFu << (lane * 8u)))
           | (static_cast<uint32_t>(val) << (lane * 8u));

    // Forward the complete 32-bit word on the final byte lane.
    if (lane == 3u)
        c->ppu->lcdWrite(offset, shadow);
}

// ---------------------------------------------------------------------------
// MMIO handlers — DMA engine (0x0180'8800 – 0x0180'881B)
//
// Same byte-accumulate / word-flush strategy as the LCD handlers.
// The DMA handler needs a Bus* for the data copy; we store a pointer to the
// Bus object in a DmaMmioCtx alongside the Ppu*.  EmulatorCore must set
// ctx->bus = &bus before the first DMA write reaches this handler.
// ---------------------------------------------------------------------------

// DmaMmioCtx is declared in Bus.h.

static uint8_t dma_read(uint32_t addr, void *ctx)
{
    DmaMmioCtx *c   = static_cast<DmaMmioCtx *>(ctx);
    uint32_t offset  = (addr - 0x01808800u) >> 2;
    uint32_t lane    = (addr - 0x01808800u) & 3u;
    uint32_t word    = c->ppu->dmaRead(offset);
    return static_cast<uint8_t>(word >> (lane * 8u));
}

static void dma_write(uint32_t addr, uint8_t val, void *ctx)
{
    DmaMmioCtx *c   = static_cast<DmaMmioCtx *>(ctx);
    uint32_t offset  = (addr - 0x01808800u) >> 2;
    uint32_t lane    = (addr - 0x01808800u) & 3u;

    uint32_t &shadow = c->shadow[offset];
    shadow = (shadow & ~(0xFFu << (lane * 8u)))
           | (static_cast<uint32_t>(val) << (lane * 8u));

    if (lane == 3u) {
        c->ppu->dmaWrite(offset, shadow, c->bus);
        shadow = 0; // clear so stale bytes don't bleed into the next write
    }
}

// Global pointer updated each time a map builder runs; exposes the live
// DmaMmioCtx so EmulatorCore can wire in the Bus back-pointer.
static DmaMmioCtx *g_dmaCtx = 0;

DmaMmioCtx *leapster_get_dma_ctx()
{
    return g_dmaCtx;
}

// ===========================================================================
// Miscellaneous MMIO contexts and handlers
//
// These mirror the corresponding handlers in toadster172's MAME leapster.cpp.
// All registers that the BIOS polls on boot are implemented here so the CPU
// does not spin in dead loops waiting for hardware that was never mapped.
// ===========================================================================

// ---------------------------------------------------------------------------
// IrqFlagCtx — interrupt flag register at 0x0180_0080
//
// Semantics (from MAME leapster_int_flag_r / _w):
//   Read:  return m_int_fired_flags | 0x80
//          (bit 7 is the EEPROM-ready flag; always set so BIOS doesn't stall)
//   Write: writing 1 to a bit ACKs (clears) that bit
// ---------------------------------------------------------------------------
struct IrqFlagCtx
{
    uint32_t fired;   // bitmask of asserted flags
    uint32_t shadow;  // write accumulator (moved from static local so it resets properly)
};

static IrqFlagCtx g_irqFlagCtx;

static uint8_t irqflag_read(uint32_t addr, void *ctx)
{
    IrqFlagCtx *c = static_cast<IrqFlagCtx *>(ctx);
    uint32_t lane = (addr - 0x01800080u) & 3u;
    uint32_t word = c->fired | 0x80u;  // bit 7 = EEPROM ready, always 1
    return static_cast<uint8_t>(word >> (lane * 8u));
}

static void irqflag_write(uint32_t addr, uint8_t val, void *ctx)
{
    IrqFlagCtx *c = static_cast<IrqFlagCtx *>(ctx);
    uint32_t lane = (addr - 0x01800080u) & 3u;
    c->shadow = (c->shadow & ~(0xFFu << (lane * 8u)))
              | (static_cast<uint32_t>(val) << (lane * 8u));
    if (lane == 3u) {
        c->fired  &= ~c->shadow;
        c->shadow  = 0;
    }
}

// ---------------------------------------------------------------------------
// EEPROM controller — 0x0180_0030 – 0x0180_003F  (4 × 32-bit registers)
//
// From MAME leapster_eeprom_r / _w:
//   offset 0 (0x30): command register — BIOS writes target address + command byte
//   offset 1 (0x34): execute register — write 2 to trigger a write
//   offset 2 (0x38): data register    — read returns eeprom[cmd>>16]
//   offset 3 (0x3C): unused, reads 0
//
// The two EEPROM banks are distinguished by bits [15:8] of the command:
//   0x26 → system EEPROM (256 bytes)
//   anything else → cartridge EEPROM (2 KB)
//
// We zero-init both banks.  The BIOS will read whatever is in them and
// proceed regardless (it treats all-zeros as "first boot / uncalibrated").
// ---------------------------------------------------------------------------
struct EepromCtx
{
    uint32_t current_cmd;
    uint8_t  system_eeprom[512];
    uint8_t  cart_eeprom[2048];
    uint32_t shadow[4];
};

static uint8_t eeprom_read(uint32_t addr, void *ctx)
{
    EepromCtx *c = static_cast<EepromCtx *>(ctx);
    uint32_t offset = (addr - 0x01800030u) >> 2;
    uint32_t lane   = (addr - 0x01800030u) & 3u;
    uint32_t word = 0;
    if (offset == 2) {
        bool sys = ((c->current_cmd >> 8) & 0xFF) == 0x26;
        uint8_t *bank = sys ? c->system_eeprom : c->cart_eeprom;
        word = bank[c->current_cmd >> 16];
    }
    return static_cast<uint8_t>(word >> (lane * 8u));
}

static void eeprom_write(uint32_t addr, uint8_t val, void *ctx)
{
    EepromCtx *c = static_cast<EepromCtx *>(ctx);
    uint32_t offset = (addr - 0x01800030u) >> 2;
    uint32_t lane   = (addr - 0x01800030u) & 3u;
    uint32_t &shadow = c->shadow[offset];
    shadow = (shadow & ~(0xFFu << (lane * 8u)))
           | (static_cast<uint32_t>(val) << (lane * 8u));
    if (lane == 3u) {
        uint32_t data = shadow;
        shadow = 0;
        switch (offset) {
        case 0: c->current_cmd = data; break;
        case 1:
            if (data == 2) {
                bool sys = ((c->current_cmd >> 8) & 0xFF) == 0x26;
                uint8_t *bank = sys ? c->system_eeprom : c->cart_eeprom;
                bank[c->current_cmd >> 16] = c->current_cmd & 0xFF;
            }
            break;
        }
    }
}

// ---------------------------------------------------------------------------
// leapsterButtonBit — LeapsterButton -> GIODataIn bit position.
//
// From MAME's toadster172 leapster.cpp INPUT_PORTS_START(leapster),
// lines 372-399. Buttons with no confirmed bit (none currently) would
// return 0 and simply never assert.
// ---------------------------------------------------------------------------
uint32_t leapsterButtonBit(LeapsterButton button)
{
    switch (button) {
        case ButtonRight:          return 0x00000080u;
        case ButtonDown:           return 0x00000100u;
        case ButtonLeft:           return 0x00000200u;
        case ButtonB:              return 0x00002000u;
        case ButtonA:              return 0x00004000u;
        case ButtonVolumeDown:     return 0x00008000u;
        case ButtonVolumeUp:       return 0x00010000u;
        case ButtonBrightnessDown: return 0x00020000u;
        case ButtonBrightnessUp:   return 0x01000000u;
        case ButtonContrast:       return 0x02000000u;
        case ButtonPause:          return 0x04000000u;
        case ButtonHint:           return 0x10000000u;
        case ButtonHome:           return 0x20000000u;
        case ButtonUp:             return 0x80000000u;
        default:                   return 0u;
    }
}

// Single ButtonsCtx instance. Mirrors the s_adcCtx / s_timerCtx pattern used
// elsewhere in this file: EmulatorCore reaches it via leapster_get_buttons_ctx()
// and writes mask once per emulated frame; gio_read() reads it via r.ctx.
static ButtonsCtx s_buttonsCtx = { 0 };

ButtonsCtx *leapster_get_buttons_ctx()
{
    return &s_buttonsCtx;
}

// ---------------------------------------------------------------------------
// GIO / button register — 0x0180_004C  (GIODataIn, read-only)
//
// Bits [31:0] are a packed bitfield of power/dock/button state.
// Set all non-button bits to 1 so the BIOS does not detect a shutdown or
// unusual docking condition. Button bits are active-low (1 = released,
// 0 = held), matching the IP_ACTIVE_LOW convention MAME's port definitions
// use.
//
// From MAME leapster_180004c_r:
//   return (0xffff_ffff & ~(0xb703_e380)) | m_buttons->read()
// 0xb703_e380 is the union of every bit returned by leapsterButtonBit().
// With no buttons pressed, m_buttons->read() = all button bits = 1, so the
// whole word is 0xFFFF_FFFF — matching the previous no-input stub exactly.
// ---------------------------------------------------------------------------
static uint8_t gio_read(uint32_t addr, void *ctx)
{
    static const uint32_t BUTTON_BITS_ALL = 0xB703E380u;

    uint32_t held = ctx ? static_cast<ButtonsCtx *>(ctx)->mask : 0u;
    uint32_t buttonField = BUTTON_BITS_ALL & ~held; // active-low
    uint32_t word = (0xFFFFFFFFu & ~BUTTON_BITS_ALL) | buttonField;

    uint32_t lane = (addr - 0x0180004Cu) & 3u;
    return static_cast<uint8_t>(word >> (lane * 8u));
}

// ---------------------------------------------------------------------------
// Hardware config register — 0x0180_9004  (read-only)
//
// From MAME leapster_1809004_r:
//   return 0x63FF_BFFF | m_cart_bit
// With no cart: m_cart_bit = 0x0400_0000 (cart-absent bit set).
// With a cart:  m_cart_bit = 0.
//
// Key bits the BIOS checks:
//   bit 22 = 0x0040_0000 → must be 0 for the display subsystem to init
//            (this is the "no LCD" bit in the bit-comment above)
//   bit 26 = 0x0400_0000 → 0 means cart present, 1 means absent
//   bits [30:28] = LCD type (4, 6, or 7 are valid for OG Leapster)
// We use the MAME default (no cart = bit 26 set).
// ---------------------------------------------------------------------------
struct HwCfgCtx
{
    bool cart_present;
    uint32_t shadow[1];
};

static uint8_t hwcfg_read(uint32_t addr, void *ctx)
{
    HwCfgCtx *c = static_cast<HwCfgCtx *>(ctx);
    uint32_t cart_bit = c->cart_present ? 0u : 0x04000000u;
    //uint32_t word = 0x63FFBFFFu | cart_bit; // correct
	uint32_t word = 0x63FFFFFFu | cart_bit; // wrong - used for now to bypass touch calib
    uint32_t lane = (addr - 0x01809004u) & 3u;
    return static_cast<uint8_t>(word >> (lane * 8u));
}

// ---------------------------------------------------------------------------
// CPU clock divider — 0x0180_9008  (r/w)
//
// The BIOS writes the desired CPU clock divider here.  We store it but do
// not change the actual emulation speed (the emulator runs at a fixed rate).
// ---------------------------------------------------------------------------
struct ClockDivCtx
{
    uint32_t value;
    uint32_t shadow;
};

static uint8_t clkdiv_read(uint32_t addr, void *ctx)
{
    ClockDivCtx *c = static_cast<ClockDivCtx *>(ctx);
    uint32_t lane = (addr - 0x01809008u) & 3u;
    return static_cast<uint8_t>(c->value >> (lane * 8u));
}

static void clkdiv_write(uint32_t addr, uint8_t val, void *ctx)
{
    ClockDivCtx *c = static_cast<ClockDivCtx *>(ctx);
    uint32_t lane = (addr - 0x01809008u) & 3u;
    c->shadow = (c->shadow & ~(0xFFu << (lane * 8u)))
              | (static_cast<uint32_t>(val) << (lane * 8u));
    if (lane == 3u) {
        c->value  = c->shadow & 0x07u;  // only low 3 bits meaningful
        c->shadow = 0;
    }
}

// ---------------------------------------------------------------------------
// Unknown read-only registers
//
// Several MMIO addresses are read by the BIOS but their purpose is unclear.
// Return values that keep the BIOS moving:
//   0x0180_1000–101B : return 0 (MAME returns 0)
//   0x0180_B000      : return 0
//   0x0180_B004      : return 0xFFFF_FFFF  (Leapster2 BIOS checks this == 0
//                      but OG Leapster BIOS does not, so 0xFFFF_FFFF is safe)
//   0x0180_B008      : return 1  (BIOS checks bit 1, which must be 0; bit 0=1
//                      keeps it from treating this as an error)
//   0x0180_D514      : UART status — return 0xA0 (TX ready + RX empty,
//                      matches MAME leapster_180d514_r)
// ---------------------------------------------------------------------------
static uint8_t unk_zero_read(uint32_t /*addr*/, void * /*ctx*/)
{
    return 0x00u;
}

// Silent write sink — used for MMIO addresses that exist on hardware but are
// not yet modelled.  Matches MAME's .nopw() / implicit-unmapped behaviour.
static void nop_write(uint32_t /*addr*/, uint8_t /*val*/, void * /*ctx*/)
{
}

static uint8_t unk_b004_read(uint32_t addr, void * /*ctx*/)
{
    // 0x0180_B004: Leapster2 checks == 0; OG doesn't.  Return 0xFF for all bytes.
    (void)addr;
    return 0xFFu;
}

static uint8_t unk_b008_read(uint32_t addr, void * /*ctx*/)
{
    // bit 1 must be 0; bit 0 = 1 signals "ready"
    uint32_t lane = (addr - 0x0180B008u) & 3u;
    uint32_t word = 0x00000001u;
    return static_cast<uint8_t>(word >> (lane * 8u));
}

static uint8_t uart_status_read(uint32_t addr, void * /*ctx*/)
{
    // 0x0180_D514: 0xA0 = bit7(TX_READY) | bit5(RX_EMPTY)
    // The BIOS does "BRNE loop, compare with 0x80" — bit7 being set means
    // the UART is ready to send.  We always say ready.
    uint32_t lane = (addr - 0x0180D514u) & 3u;
    uint32_t word = 0x000000A0u;
    return static_cast<uint8_t>(word >> (lane * 8u));
}

// UART data
static void (*g_uart_callback)(void*, char) = 0;
static void *g_uart_callback_ctx = 0;

void leapster_set_uart_callback(void (*fn)(void*, char), void *ctx)
{
    g_uart_callback     = fn;
    g_uart_callback_ctx = ctx;
}

static void uart_tx_write(uint32_t /*addr*/, uint8_t val, void * /*ctx*/)
{
    if (g_uart_callback)
        g_uart_callback(g_uart_callback_ctx, static_cast<char>(val));
}

// ---------------------------------------------------------------------------
// Scratch register — 0x0180_C000 – 0x0180_C003  (1 × 32-bit)
//
// Not mapped in MAME; the BIOS writes 0xCAFE00FF here as a boot sentinel.
// The hardware appears to ignore it (open-bus on reads), but we implement
// it as a readable R/W register in case the BIOS later reads it back.
// ---------------------------------------------------------------------------
static uint8_t g_scratch_c000[256] = {};

static uint8_t scratch_c000_read(uint32_t addr, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x0180C000u) & 0xFFu;
    return g_scratch_c000[offset];
}

static void scratch_c000_write(uint32_t addr, uint8_t val, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x0180C000u) & 0xFFu;
    g_scratch_c000[offset] = val;
}

static uint8_t g_scratch_1000[256] = {};

static uint8_t scratch_1000_read(uint32_t addr, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x01801000u) & 0xFFu;
    return g_scratch_1000[offset];
}

static void scratch_1000_write(uint32_t addr, uint8_t val, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x01801000u) & 0xFFu;
    g_scratch_1000[offset] = val;
}

static uint8_t g_scratch_8000[128] = {};

static uint8_t scratch_8000_read(uint32_t addr, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x01808000u) & 0xFFu;
    return g_scratch_8000[offset];
}

static void scratch_8000_write(uint32_t addr, uint8_t val, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x01808000u) & 0xFFu;
    g_scratch_8000[offset] = val;
}

static uint8_t g_scratch_80a0[352] = {};

static uint8_t scratch_80a0_read(uint32_t addr, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x018080a0u) && 0x1FFu;
    return g_scratch_80a0[offset];
}

static void scratch_80a0_write(uint32_t addr, uint8_t val, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x018080a0u) & 0x1FFu;
    g_scratch_80a0[offset] = val;
}

static uint8_t g_scratch_9080[128] = {};

static uint8_t scratch_9080_read(uint32_t addr, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x01809080u) & 0x7Fu;
    return g_scratch_9080[offset];
}

static void scratch_9080_write(uint32_t addr, uint8_t val, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x01809080u) & 0x7Fu;
    g_scratch_9080[offset] = val;
}

static uint8_t g_scratch_2000[32] = {};

static uint8_t scratch_2000_read(uint32_t addr, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x01802000u) & 0x1Fu;
    return g_scratch_2000[offset];
}

static void scratch_2000_write(uint32_t addr, uint8_t val, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x01802000u) & 0x1Fu;
    g_scratch_2000[offset] = val;
}

static uint8_t g_scratch_20e0[32] = {};

static uint8_t scratch_20e0_read(uint32_t addr, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x018020e0u) & 0x1Fu;
    return g_scratch_20e0[offset];
}

static void scratch_20e0_write(uint32_t addr, uint8_t val, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x018020e0u) & 0x1Fu;
    g_scratch_20e0[offset] = val;
}

static uint8_t g_scratch_a000[256] = {};

static uint8_t scratch_a000_read(uint32_t addr, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x0180a000u) & 0xFFu;
    return g_scratch_a000[offset];
}

static void scratch_a000_write(uint32_t addr, uint8_t val, void * /*ctx*/)
{
    uint32_t offset = (addr - 0x0180a000u) & 0xFFu;
    g_scratch_a000[offset] = val;
}

//static uint8_t g_scratch_b000[256] = {};

//static uint8_t scratch_b000_read(uint32_t addr, void * /*ctx*/)
//{
//    uint32_t offset = (addr - 0x0180b000u) & 0xFFu;
//    return g_scratch_b000[offset];
//}

//static void scratch_b000_write(uint32_t addr, uint8_t val, void * /*ctx*/)
//{
//    uint32_t offset = (addr - 0x0180b000u) & 0xFFu;
//    g_scratch_b000[offset] = val;
//}


// ---------------------------------------------------------------------------
// Timer registers — 0x0180_D000 – 0x0180_D8FF
//
// Three hardware timers.  The BIOS uses them for scheduling, delay loops,
// and the RTOS tick.  From MAME leapster_timer_r / _w:
//
//   Timer 0: registers at 0x0180_D084 / D088 / D08C  (tick / ctrl / limit)
//   Timer 1: registers at 0x0180_D400 / D404 / D408
//   Timer 2: registers at 0x0180_D800 / D804 / D808
//
//   Timer register layout (per timer, 3 × 32-bit):
//     +0: tick count (r/w)
//     +4: control    (r/w)  bit 0 = IRQ enable
//     +8: max ticks  (r/w)
//
//   Timer IRQs: timer0=0x19, timer1=0x1A, timer2=0x1E
//
//   The tick clock is 16 MHz.  For simplicity we don't increment ticks in
//   real time (we have no wall-clock timer here), so the BIOS's delay loops
//   may run faster than intended — acceptable for now.
//
// We also handle the special offsets 0x0180_D510 (UART TX) and
// 0x0180_D514 (UART status) which fall in the same 0x0900-byte window.
// ---------------------------------------------------------------------------
static const uint32_t TIMER_BASE = 0x0180D000u;
// Timer 0 base within the window: offset 0x084
// Timer 1 base: offset 0x400
// Timer 2 base: offset 0x800
static const uint32_t T_OFFSETS[3] = { 0x084u, 0x400u, 0x800u };

static uint8_t timer_read(uint32_t addr, void *ctx)
{
    TimerCtx *c = static_cast<TimerCtx *>(ctx);
    uint32_t off  = addr - TIMER_BASE;

    // UART status at D514
    if (off >= 0x514u && off <= 0x517u)
        return uart_status_read(addr, 0);

    // Find which timer and register
    int idx = -1;
    uint32_t reg_off = 0;
    for (int i = 0; i < 3; ++i) {
        if (off >= T_OFFSETS[i] && off < T_OFFSETS[i] + 12u) {
            idx = i;
            reg_off = off - T_OFFSETS[i];
            break;
        }
    }
    if (idx < 0) return 0x00u;

    uint32_t reg_idx = reg_off >> 2;   // 0=ticks, 1=ctrl, 2=limit
    uint32_t lane    = reg_off & 3u;
    uint32_t word = 0;
    switch (reg_idx) {
    case 0: {
        // Free-running counter: base value written by firmware plus the
        // number of 16 MHz ticks that have elapsed since that write.
        uint32_t hz = (c->cpuHz > 0u) ? c->cpuHz : 96000000u;
        uint64_t elapsed_cpu   = c->totalCpuCycles - c->cpuCyclesAtWrite[idx];
        uint32_t elapsed_ticks = static_cast<uint32_t>(elapsed_cpu * 16000000ULL / hz);
        word = c->ticks[idx] + elapsed_ticks;
        break;
    }
    case 1: word = c->ctrl[idx];  break;
    case 2: word = c->limit[idx]; break;
    }
    return static_cast<uint8_t>(word >> (lane * 8u));
}

static void timer_write(uint32_t addr, uint8_t val, void *ctx)
{
    TimerCtx *c = static_cast<TimerCtx *>(ctx);
    uint32_t off = addr - TIMER_BASE;

    // UART TX at 0xD510 — char is in byte 0 (lane 0) of the 32-bit word.
    // MAME: printf("%c", data) fires once per 32-bit ST with the full word value.
    // The BIOS uses a 32-bit ST, so we see 4 consecutive byte writes (lanes 0–3).
    // We assemble into uart_tx_shadow and fire on lane 3 (last byte of the word)
    // so we emit exactly once per store — matching MAME's one-write-per-char.
    if (off >= 0x510u && off <= 0x513u) {
        uint32_t lane = off - 0x510u;
        c->uart_tx_shadow = (c->uart_tx_shadow & ~(0xFFu << (lane * 8u)))
                          | (static_cast<uint32_t>(val) << (lane * 8u));
        if (lane == 3u) {
            // Low byte of the assembled word is the character (MAME: data & 0xFF).
            uint8_t ch = static_cast<uint8_t>(c->uart_tx_shadow & 0xFFu);
            c->uart_tx_shadow = 0;
            uart_tx_write(addr, ch, 0);
        }
        return;
    }

    // UART status at 0xD514 — MAME: if (data == 0x44) assert IRQ 0x1b.
    // "MQX blocks when the output queue fills, so the UART IRQ must have
    //  at least bare-bones emulation for transfer" — toadster172.
    // 0x44 = bit6 (TX_SEND) | bit2 (IRQ_CLR): the driver writes this to
    // acknowledge a completed transfer and request the next IRQ.
    // MAME receives a full 32-bit word; we reassemble from 4 byte writes.
    if (off >= 0x514u && off <= 0x517u) {
        uint32_t lane = off - 0x514u;
        c->uart_st_shadow = (c->uart_st_shadow & ~(0xFFu << (lane * 8u)))
                          | (static_cast<uint32_t>(val) << (lane * 8u));
        if (lane == 3u) {
            // Fire when the BIOS wrote 0x00000044 (MAME: data == 0x44).
            if (c->uart_st_shadow == 0x44u && c->cpu)
                c->cpu->assertIrq(0x1b);
            c->uart_st_shadow = 0;
        }
        return;
    }

    int idx = -1;
    uint32_t reg_off = 0;
    for (int i = 0; i < 3; ++i) {
        if (off >= T_OFFSETS[i] && off < T_OFFSETS[i] + 12u) {
            idx = i;
            reg_off = off - T_OFFSETS[i];
            break;
        }
    }
    if (idx < 0) return;

    uint32_t reg_idx = reg_off >> 2;
    uint32_t lane    = reg_off & 3u;
    uint32_t &shadow  = c->shadow[idx][reg_idx];
    shadow = (shadow & ~(0xFFu << (lane * 8u)))
           | (static_cast<uint32_t>(val) << (lane * 8u));
    if (lane == 3u) {
        uint32_t data = shadow;
        shadow = 0;
        switch (reg_idx) {
        case 0:
            c->ticks[idx] = data;
            c->cpuCyclesAtWrite[idx] = c->totalCpuCycles; // snapshot for free-running read
            break;
        case 1: c->ctrl[idx]  = data; break;
        case 2: {
            // Bug fix: when the BIOS writes a new limit, first add the
            // elapsed ticks to the base count and re-anchor cpuCyclesAtWrite
            // so that future reads / overflow checks start from NOW.
            // MAME does the equivalent by adding elapsed().as_ticks(16MHz)
            // to m_timer_ticks before rescheduling the overflow timer.
            uint32_t hz = (c->cpuHz > 0u) ? c->cpuHz : 96000000u;
            uint64_t elapsed_cpu   = c->totalCpuCycles - c->cpuCyclesAtWrite[idx];
            uint32_t elapsed_ticks = static_cast<uint32_t>(
                                         elapsed_cpu * 16000000ULL / hz);
            c->ticks[idx]             += elapsed_ticks;
            c->cpuCyclesAtWrite[idx]   = c->totalCpuCycles;
            c->limit[idx]              = data;
            break;
        }
        }
    }
}

// ---------------------------------------------------------------------------
// leapster_timer_tick — see Bus.h.  TIMER_IRQS mirrors MAME's
// leapster_state::TIMER_IRQS = {0x19, 0x1a, 0x1e} (timer0/1/2).
// ---------------------------------------------------------------------------
static const int TIMER_IRQS[3] = { 0x19, 0x1a, 0x1e };

void leapster_timer_tick(TimerCtx *c)
{
    if (!c || !c->cpu) return;

    uint32_t hz = (c->cpuHz > 0u) ? c->cpuHz : 96000000u;

    for (int i = 0; i < 3; ++i) {
        // Same elapsed-ticks computation timer_read() uses for free-running
        // reads — keeps overflow detection consistent with what the BIOS
        // observes when it polls the tick register directly.
        uint64_t elapsed_cpu   = c->totalCpuCycles - c->cpuCyclesAtWrite[i];
        uint32_t elapsed_ticks = static_cast<uint32_t>(elapsed_cpu * 16000000ULL / hz);
        uint64_t current_ticks = static_cast<uint64_t>(c->ticks[i]) + elapsed_ticks;

        if (current_ticks < c->limit[i])
            continue; // not yet at limit — matches MAME's >= comparison below

        // Overflow: MAME's leapster_timer_overflow() resets ticks to 0 and
        // reschedules the emu_timer for a full period (m_timer_max[i]
        // ticks from now).  We mirror that by zeroing ticks[] and
        // snapshotting cpuCyclesAtWrite[] to "now", so the next overflow is
        // measured from this point rather than firing every step thereafter.
        c->ticks[i] = 0;
        c->cpuCyclesAtWrite[i] = c->totalCpuCycles;

        // Only fire the IRQ if the timer's interrupt-enable bit is set —
        // MAME: if (BIT(m_timer_control[param], 0)) set_input_line(...).
        if (c->ctrl[i] & 0x01u)
            c->cpu->assertIrq(TIMER_IRQS[i]);
    }
}

// ---------------------------------------------------------------------------
// ADC controller — 0x0180_0090 – 0x0180_00AB  (7 × 32-bit registers)
//
// From MAME leapster_adc_r / _w:
//   offset 0–3: channel control (ch0 bit15=enable; disables ADC timer if clear)
//   offset 4 (0x00A0): FIFO pop — returns next entry (channel|data)
//   offset 5 (0x00A4): unknown
//   offset 6 (0x00A8): status  — bit 8 = 0 means data pending
//
// The touchscreen init sequence (from MAME): on first enable of ch0, push
// 17 dummy packets and fire ADC IRQ 0x10.  The BIOS reads and discards all
// 17 before declaring the touchscreen ready.
//
// We push all 17 on first enable and fire the IRQ into the CPU's pending_ints.
// For this we need a pointer back to the Cpu so we can call assertIrq().
// We pass it via the ctx pointer alongside the channel control state.
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// fire_adc_interrupt — mirrors MAME's leapster_state::fire_adc_interrupt():
//
//   m_int_fired_flags |= 0x100;
//   m_maincpu->set_input_line(0x10, ASSERT_LINE);
//
// Both halves matter: the CPU IRQ line wakes the ISR, and the 0x100 bit in
// the shared "int flag" register (0x0180_0080, see IrqFlagCtx above) is what
// the ISR reads to confirm ADC was the source and to ACK it (write-1-clears).
// Previously only the CPU line was asserted here, so g_irqFlagCtx.fired
// never had bit 0x100 set — the flag register would read back 0x80 forever,
// meaning any BIOS code path that gates on this bit before servicing/ACKing
// the touchscreen IRQ could spin indefinitely.
// ---------------------------------------------------------------------------
static void fire_adc_interrupt(AdcCtx *c)
{
    g_irqFlagCtx.fired |= 0x100u;
    if (c->cpu)
        c->cpu->assertIrq(0x10);
}

static void adc_fifo_push(AdcCtx *c, int channel, uint32_t data)
{
    c->fifo[c->fifo_head] = static_cast<uint32_t>((channel << 16) | (data << 5));
    c->fifo_head = (c->fifo_head + 1) % (sizeof(c->fifo) / sizeof(c->fifo[0]));
    c->fifo_empty = false;
}

static uint32_t adc_fifo_pop(AdcCtx *c)
{
    if (c->fifo_empty) return 0;
    uint32_t ret = c->fifo[c->fifo_base];
    c->fifo_base = (c->fifo_base + 1) % (sizeof(c->fifo) / sizeof(c->fifo[0]));
    c->fifo_empty = (c->fifo_head == c->fifo_base);
    return ret;
}

static uint8_t adc_read(uint32_t addr, void *ctx)
{
    AdcCtx *c = static_cast<AdcCtx *>(ctx);
    uint32_t offset = (addr - 0x01800090u) >> 2;
    uint32_t lane   = (addr - 0x01800090u) & 3u;
    uint32_t word   = 0;
    switch (offset) {
    case 0: case 1: case 2: case 3:
        word = c->ch_ctrl[offset]; break;
    case 4: // FIFO pop
        word = adc_fifo_pop(c); break;
    case 5:
        word = 0; break;
    case 6: // status — bit8=0 means data waiting
        word = c->fifo_empty ? (1u << 8) : 0u; break;
    }
    return static_cast<uint8_t>(word >> (lane * 8u));
}

static void adc_write(uint32_t addr, uint8_t val, void *ctx)
{
    AdcCtx *c = static_cast<AdcCtx *>(ctx);
    uint32_t offset = (addr - 0x01800090u) >> 2;
    uint32_t lane   = (addr - 0x01800090u) & 3u;
    uint32_t &shadow = c->shadow[offset];
    shadow = (shadow & ~(0xFFu << (lane * 8u)))
           | (static_cast<uint32_t>(val) << (lane * 8u));
    if (lane != 3u) return;
    uint32_t data = shadow; shadow = 0;

    if (offset < 4) {
        c->ch_ctrl[offset] = data;
        // Channel 0: touchscreen enable
        if (offset == 0) {
            if (data & 0x8000u) {
                if (!c->ts_initted) {
                    // Push 17 dummy packets then fire ADC IRQ 0x10.
                    // The BIOS reads and discards all 17 before declaring the
                    // touchscreen ready (per MAME comment).
                    for (int i = 0; i < 17; ++i)
                        adc_fifo_push(c, 0, 0);
                    c->ts_initted  = true;
                    c->adc_enabled = true;
                    fire_adc_interrupt(c);
                } else {
                    // Re-enable after a disable: resume 60 Hz ticking.
                    c->adc_enabled = true;
                }
            } else {
                // Bit15 cleared: stop the 60 Hz tick stream.
                c->adc_enabled = false;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// leapster_adc_frame_tick — called once per emulated frame (~60 Hz)
//
// Mirrors MAME's leapster_touch_adc_update timer callback.  When the ADC
// channel 0 is enabled (ch0 bit15 set) and the init sequence has completed,
// push two groups of six samples into the FIFO and fire IRQ 0x10:
//
//   [pressure, pressure, x, y, pressure, pressure] × 2
//
// pressure = 0x7FF when the stylus is down, 0x000 when lifted.
// The BIOS discards samples where the average of pressure slots > 0x7F0
// (i.e. pressure = 0 means "no touch").
//
// Coordinates are passed in ADC units (0x000–0x7F0); EmulatorCore converts
// from Leapster-pixel space (0–159) before each call.
// ---------------------------------------------------------------------------
void leapster_adc_frame_tick(AdcCtx *c)
{
    if (!c || !c->adc_enabled || !c->ts_initted)
        return;

    const uint32_t pressure = c->touch_down ? 0x7FFu : 0u;
    const uint32_t ax = c->touch_x_adc;
    const uint32_t ay = c->touch_y_adc;

    // Two identical groups of six samples (matches MAME's push sequence).
    for (int g = 0; g < 2; ++g) {
        adc_fifo_push(c, 0, pressure);
        adc_fifo_push(c, 0, pressure);
        adc_fifo_push(c, 0, ax);
        adc_fifo_push(c, 0, ay);
        adc_fifo_push(c, 0, pressure);
        adc_fifo_push(c, 0, pressure);
    }

    fire_adc_interrupt(c);
}

// ---------------------------------------------------------------------------
// Audio voice command — 0x0180_2070 (w) / 0x0180_2078 (r)
//
// Write: lower 3 bits = voice index, upper bits = command (0x10 = trigger).
//        After processing, assert audio IRQ 0x1D so the BIOS ACKs and continues.
// Read:  bitmask of active voices.  Return 0 (no voices active) initially;
//        once the audio driver is running it will issue new voice commands.
// ---------------------------------------------------------------------------

static uint8_t audiovoice_read(uint32_t addr, void *ctx)
{
    AudioVoiceCtx *c = static_cast<AudioVoiceCtx *>(ctx);
    uint32_t lane = (addr - 0x01802078u) & 3u;
    return static_cast<uint8_t>(c->active_voices >> (lane * 8u));
}

static void audiovoice_cmd_write(uint32_t addr, uint8_t val, void *ctx)
{
    AudioVoiceCtx *c = static_cast<AudioVoiceCtx *>(ctx);
    uint32_t lane = (addr - 0x01802070u) & 3u;
    c->shadow_cmd = (c->shadow_cmd & ~(0xFFu << (lane * 8u)))
                  | (static_cast<uint32_t>(val) << (lane * 8u));
    if (lane == 3u) {
        // ACK immediately (IRQ 0x1D) so the audio driver doesn't stall
        if (c->cpu)
            c->cpu->assertIrq(0x1D);
        c->shadow_cmd = 0;
    }
}

// Global contexts — static storage so they survive beyond builder calls.
// One set per map instance (we only ever have one machine at a time).
static EepromCtx     g_eepromCtx;
static HwCfgCtx      g_hwCfgCtx;
static ClockDivCtx   g_clkDivCtx;
static TimerCtx      g_timerCtx;
static AdcCtx        g_adcCtx;
static AudioVoiceCtx g_audioVoiceCtx;
static LcdMmioCtx    g_lcdCtx;

// ---------------------------------------------------------------------------
// ROM mirror read handler — used for the 0x00000000–0x007FFFFF window.
//
// MAME maps the Leapster BIOS ROM at BOTH 0x40000000 (primary, 2 MB) AND
// 0x00000000–0x007FFFFF (8 MB window mirroring the same 2 MB ROM):
//   map(0x00000000, 0x007fffff).mirror(0x40000000).rom().region("maincpu", 0)
//
// The BIOS code running at 0x40xxxxxx regularly computes data pointers into
// the low alias (e.g. `ASL r0, r16, 3` producing 0x00489B60) and reads
// through them.  Because the window is 4× the physical ROM size we wrap the
// byte offset modulo rom_size on every access.
// ---------------------------------------------------------------------------
struct RomMirrorCtx { const uint8_t *data; uint32_t size; };
static RomMirrorCtx g_romMirrorCtx;

static uint8_t rom_mirror_read(uint32_t addr, void *ctx)
{
    RomMirrorCtx *c = static_cast<RomMirrorCtx *>(ctx);

    // No physical ROM backing this window yet (e.g. a cartridge was loaded
    // before any BIOS ROM, so wireSubsystems() rebuilt the map with
    // rom == null / rom_size == 0). Modulo-by-zero below would be undefined
    // behaviour (observed in practice as a 0xC0000094 divide-by-zero crash),
    // so treat the window as open-bus until a real BIOS ROM is loaded.
    if (c->size == 0 || c->data == 0)
        return 0xFFu;

    uint32_t offset = addr % c->size;   // wrap into physical ROM
    return c->data[offset];
}

// ---------------------------------------------------------------------------
// Extended RAM scratch buffer — 0x3C200000 – 0x3FFFFFFF (62 MB window).
//
// MAME unconditionally maps this range as RAM for ALL Leapster variants:
//   map(0x3c200000, 0x3fffffff).ram();
//
// The MQX RTOS heap and other OS data structures may be placed here even on
// the 2MB OG Leapster (the BIOS doesn't bounds-check against physical RAM
// size).  Allocating the full 62MB as a single flat buffer matches MAME and
// rules out any stray writes/reads silently going to unmapped space.
//
// This buffer is zero-initialised at program start (static storage duration)
// and intentionally NOT reset between emulation sessions — the BIOS will
// reinitialise whatever it needs.  reset_mmio_contexts() does not touch it
// either, matching MAME's .ram() semantics (no explicit clear on reset).
//
// 62 MB = (0x40000000 - 0x3C200000) = 0x03E00000 bytes.
// ---------------------------------------------------------------------------
static const uint32_t EXT_RAM_BASE = 0x3C200000u;
static const uint32_t EXT_RAM_SIZE = 0x03E00000u; // 62 MB
static uint8_t g_extRam[EXT_RAM_SIZE]; // zero-initialised by C++ static rules

// Accessors so EmulatorCore can wire in the Cpu* after map construction.
AdcCtx        *leapster_get_adc_ctx()        { return &g_adcCtx; }
AudioVoiceCtx *leapster_get_audiovoice_ctx() { return &g_audioVoiceCtx; }
TimerCtx      *leapster_get_timer_ctx()      { return &g_timerCtx; }

static void reset_mmio_contexts(bool cart_present)
{
    g_irqFlagCtx.fired  = 0;
    g_irqFlagCtx.shadow = 0;

    g_eepromCtx.current_cmd = 0;
    for (int i = 0; i < 4; ++i) g_eepromCtx.shadow[i] = 0;
    // Leave EEPROM data intact so calibration survives resets within a session.

    g_hwCfgCtx.cart_present = cart_present;
    g_hwCfgCtx.shadow[0]    = 0;

    g_clkDivCtx.value  = 0;
    g_clkDivCtx.shadow = 0;

    // Timer — reset but preserve cpu pointer and clock rate
    {
        Cpu     *saved_cpu = g_timerCtx.cpu;
        uint32_t saved_hz  = g_timerCtx.cpuHz;
        g_timerCtx = TimerCtx();
        g_timerCtx.cpu   = saved_cpu;
        g_timerCtx.cpuHz = saved_hz;
        for (int t = 0; t < 3; ++t) {
            g_timerCtx.limit[t] = 0xFFFFFFFFu;
        }
    }

    // ADC — reset but preserve cpu pointer
    Cpu *saved_cpu = g_adcCtx.cpu;
    g_adcCtx = AdcCtx();
    g_adcCtx.cpu          = saved_cpu;
    g_adcCtx.fifo_empty   = true;
    g_adcCtx.adc_enabled  = false;
    g_adcCtx.touch_down   = false;
    g_adcCtx.touch_x_adc  = 0x3DFu; // default center (matches MAME PORT_BIT default)
    g_adcCtx.touch_y_adc  = 0x3DFu;

    // AudioVoice — reset but preserve cpu pointer
    Cpu *saved_cpu2 = g_audioVoiceCtx.cpu;
    g_audioVoiceCtx = AudioVoiceCtx();
    g_audioVoiceCtx.cpu = saved_cpu2;

    // LCD controller — clear byte-accumulator shadows; preserve Ppu pointer
    {
        Ppu *saved_ppu = g_lcdCtx.ppu;
        g_lcdCtx = LcdMmioCtx();
        g_lcdCtx.ppu = saved_ppu;
    }

    // DMA engine — clear byte-accumulator shadows; preserve Ppu and Bus pointers
    if (g_dmaCtx)
    {
        Ppu *saved_ppu = g_dmaCtx->ppu;
        Bus *saved_bus = g_dmaCtx->bus;
        *g_dmaCtx = DmaMmioCtx();
        g_dmaCtx->ppu = saved_ppu;
        g_dmaCtx->bus = saved_bus;
    }

    // MMIO-backed scratch RAM regions — clear so reset looks like cold boot
    std::memset(g_scratch_c000, 0, sizeof(g_scratch_c000));
    std::memset(g_scratch_1000, 0, sizeof(g_scratch_1000));
    std::memset(g_scratch_8000, 0, sizeof(g_scratch_8000));
    std::memset(g_scratch_80a0, 0, sizeof(g_scratch_80a0));
	std::memset(g_scratch_9080, 0, sizeof(g_scratch_9080));
	std::memset(g_scratch_2000, 0, sizeof(g_scratch_2000));
	std::memset(g_scratch_20e0, 0, sizeof(g_scratch_20e0));
	std::memset(g_scratch_a000, 0, sizeof(g_scratch_a000));
}

void leapster_reset_mmio(bool cart_present) { reset_mmio_contexts(cart_present); }


// ===========================================================================
// build_vram_only_map
//
// Minimal pre-BIOS bus map — contains exactly what loadTestFrame() and
// pushFrame() require before any ROM is loaded:
//   0x03000000 – 0x0300FFFF  VRAM direct R/W (64 KB)
//   0x03010000 – 0x0302FFFF  VRAM overflow sink (silent discard, 128 KB)
//   0x01808084 – 0x0180809B  LCD controller MMIO (7 × 32-bit registers)
//
// wireSubsystems() replaces this map in full once a BIOS ROM is loaded.
// ===========================================================================
std::vector<MemoryRegion> build_vram_only_map(DisplayDevice *display)
{
    Ppu *ppu = static_cast<Ppu *>(display);
    std::vector<MemoryRegion> map;

    // VRAM — 0x03000000 – 0x0300FFFF (64 KB, direct R/W)
    {
        MemoryRegion r;
        r.base          = 0x03000000u;
        r.size          = 64u * 1024u;
        r.read_ptr      = ppu->vramPtr();
        r.write_ptr     = ppu->vramPtr();
        r.read_handler  = 0;
        r.write_handler = 0;
        r.ctx           = 0;
        map.push_back(r);
    }

    // VRAM overflow sink — 0x03010000 – 0x0302FFFF (128 KB, silent discard)
    {
        MemoryRegion r;
        r.base          = 0x03010000u;
        r.size          = 0x00020000u;
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = 0;
        r.write_handler = 0;
        r.ctx           = 0;
        map.push_back(r);
    }

    // LCD controller MMIO — 0x01808084 – 0x0180809B (7 × 32-bit registers)
    {
        static LcdMmioCtx lcdCtx;
        lcdCtx.ppu = ppu;
        for (int i = 0; i < 7; ++i) lcdCtx.shadow[i] = 0u;

        MemoryRegion r;
        r.base          = 0x01808084u;
        r.size          = 7u * 4u;
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = lcd_read;
        r.write_handler = lcd_write;
        r.ctx           = static_cast<void *>(&lcdCtx);
        map.push_back(r);
    }

    return map;
}

// ===========================================================================
// build_leapster_2003_map
//
// Memory map for the original 2003 Leapster hardware.
// Addresses confirmed against toadster172's MAME fork; see Bus.h for the
// format of each push_back call.
//
// Address layout (ascending order):
//
//   0x00000000 – 0x007FFFFF   BIOS ROM low alias   (8 MB mirrored window, read-only)
//   0x01804000 – 0x01804FFF   Audio MMIO          (MMIO, 4 KB window)
//   0x01808084 – 0x0180809B   LCD controller MMIO (MMIO, 7 × 32-bit regs)
//   0x01808800 – 0x0180881B   DMA engine MMIO     (MMIO, 5 × 32-bit regs)
//   0x03000000 – 0x0300FFFF   VRAM                (direct R/W, 64 KB)
//   0x3C000000 – 0x3C1FFFFF   Main RAM            (direct, 2 MB default)
//   0x40000000 – 0x401FFFFF   BIOS ROM            (direct read-only, 2 MB)
//
// VRAM is wired as a direct R/W region backed by Ppu::vramPtr() so the CPU
// can read and write pixel data at full bus speed without an MMIO dispatch
// per byte.  The DMA engine, which also writes to VRAM, does so through
// Bus::write32 and therefore takes the same direct path automatically.
//
// ROM is read-only: write_ptr is null and write_handler is null, so any CPU
// write to the ROM range is silently discarded by Bus::write8.
// ===========================================================================
std::vector<MemoryRegion> build_leapster_2003_map(
    uint8_t       *ram,      uint32_t ram_size,
    const uint8_t *rom,      uint32_t rom_size,
    AudioDevice   *audio,
    DisplayDevice *display,
    const uint8_t *cart,     uint32_t cart_size)
{
    // display is the Ppu viewed through its DisplayDevice alias; cast it back.
    Ppu *ppu = static_cast<Ppu *>(display);

    std::vector<MemoryRegion> map;

    // -----------------------------------------------------------------------
    // Reset all MMIO contexts for this new map instance.
    // cart_present = true if a cart blob was supplied.
    // -----------------------------------------------------------------------
    reset_mmio_contexts(cart != 0 && cart_size > 0);

    // -----------------------------------------------------------------------
    // Interrupt flag register — 0x0180_0080 (4 bytes, r/w)
    //
    // BIOS polls this to check if EEPROM, ADC, audio, and other IRQs have
    // fired.  Bit 7 is the EEPROM-ready "always-set" sentinel.
    // -----------------------------------------------------------------------
    {
        MemoryRegion r;
        r.base          = 0x01800080u;
        r.size          = 4u;
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = irqflag_read;
        r.write_handler = irqflag_write;
        r.ctx           = static_cast<void *>(&g_irqFlagCtx);
        map.push_back(r);
    }

    // -----------------------------------------------------------------------
    // EEPROM controller — 0x0180_0030 – 0x0180_003F (4 × 32-bit regs)
    // -----------------------------------------------------------------------
    {
        MemoryRegion r;
        r.base          = 0x01800030u;
        r.size          = 16u;
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = eeprom_read;
        r.write_handler = eeprom_write;
        r.ctx           = static_cast<void *>(&g_eepromCtx);
        map.push_back(r);
    }

    // -----------------------------------------------------------------------
    // GPIO / pin-mux control — 0x0180_0040–0x0180_004B  (3 × 32-bit)
    //
    // The BIOS sequence at 0x400764D8 reads/writes these three registers
    // (0x01800044, 0x01800048, 0x01800050) with LD.DI / ST.DI, performing
    // bit-field operations that configure pin multiplexing.  MAME has no
    // explicit entry for this range — its address map returns 0 on reads and
    // silently discards writes via the default unmapped handler.  We replicate
    // that behaviour here with unk_zero_read + nop_write.
    //
    // Range ends at 0x4B to leave room for the GIO DataIn register at 0x4C.
    // -----------------------------------------------------------------------
    {
        MemoryRegion r;
        r.base          = 0x01800040u;
        r.size          = 12u;   // 0x40–0x4B inclusive
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = unk_zero_read;
        r.write_handler = nop_write;
        r.ctx           = 0;
        map.push_back(r);
    }

    // -----------------------------------------------------------------------
    // GIO / button register — 0x0180_004C (4 bytes, read-only)
    // -----------------------------------------------------------------------
    {
        MemoryRegion r;
        r.base          = 0x0180004Cu;
        r.size          = 4u;
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = gio_read;
        r.write_handler = 0;
        r.ctx           = leapster_get_buttons_ctx();
        map.push_back(r);
    }

    // -----------------------------------------------------------------------
    // GPIO / pin-mux control — 0x0180_0050–0x0180_005F  (4 × 32-bit)
    //
    // Continuation of the pin-mux block above (0x01800050 is accessed by the
    // same BIOS sequence).  Same silent read-zero / write-ignore behaviour.
    // -----------------------------------------------------------------------
    {
        MemoryRegion r;
        r.base          = 0x01800050u;
        r.size          = 48u;   // 0x50–0x5F inclusive
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = unk_zero_read;
        r.write_handler = nop_write;
        r.ctx           = 0;
        map.push_back(r);
    }

    // -----------------------------------------------------------------------
    // ADC controller — 0x0180_0090 – 0x0180_00AB (7 × 32-bit regs)
    // Handles touchscreen init sequence expected by the BIOS.
    // -----------------------------------------------------------------------
    {
        MemoryRegion r;
        r.base          = 0x01800090u;
        r.size          = 28u;  // 7 × 4 bytes
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = adc_read;
        r.write_handler = adc_write;
        r.ctx           = static_cast<void *>(&g_adcCtx);
        map.push_back(r);
    }

    // -----------------------------------------------------------------------
    // 0x01801000 is covered by the scratch_1000 r/w region added later.
    // (Removed unk_zero_read stub that was shadowing scratch writes here.)

    // -----------------------------------------------------------------------
    // Audio voice command — 0x0180_2070 (write) / 0x0180_2078 (read)
    // -----------------------------------------------------------------------
    {
        // Write register (4 bytes)
        MemoryRegion r;
        r.base          = 0x01802070u;
        r.size          = 4u;
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = 0;
        r.write_handler = audiovoice_cmd_write;
        r.ctx           = static_cast<void *>(&g_audioVoiceCtx);
        map.push_back(r);
    }
    {
        // Read register (4 bytes)
        MemoryRegion r;
        r.base          = 0x01802078u;
        r.size          = 4u;
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = audiovoice_read;
        r.write_handler = 0;
        r.ctx           = static_cast<void *>(&g_audioVoiceCtx);
        map.push_back(r);
    }
	
	// Unknown audio ctrl reg - observed writes of 0x0008/0x0004, purpose TBD
	{
        MemoryRegion r;
        r.base          = 0x018020f4u;
        r.size          = 2u;
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = 0;
        r.write_handler = 0; // null write handler for now
        r.ctx           = 0;
        map.push_back(r);
    }

	// Unknown scratch - 0x0180_2000 - _201F
	// Leapster1 and Leapster2 BIOS attempts to write 0x0010 to 0x01802000 during boot,
	// purpose otherwise unknown
	{
		MemoryRegion r;
		r.base          = 0x01802000u;
		r.size          = 32u;
		r.read_ptr      = 0;
		r.write_ptr     = 0;
		r.read_handler  = scratch_2000_read;
		r.write_handler = scratch_2000_write;
		r.ctx           = 0;
		map.push_back(r);
	}
	
	// Unknown scratch - 0x0180_20E0 - _20EF
	// Leapster1 and Leapster2 BIOS attempt to write 0x8000 to _20E0 and 0x0000 to _20E4
	// during boot, purpose otherwise unknown
	{
		MemoryRegion r;
		r.base          = 0x018020E0u;
		r.size          = 32u;
		r.read_ptr      = 0;
		r.write_ptr     = 0;
		r.read_handler  = scratch_20e0_read;
		r.write_handler = scratch_20e0_write;
		r.ctx           = 0;
		map.push_back(r);
	}
	
	// Unknown scratch - 0x0180_A000 - _A0FF
	{
		MemoryRegion r;
		r.base          = 0x0180A000u;
		r.size          = 256u;
		r.read_ptr      = 0;
		r.write_ptr     = 0;
		r.read_handler  = scratch_a000_read;
		r.write_handler = scratch_a000_write;
		r.ctx           = 0;
		map.push_back(r);
	}
	
    // -----------------------------------------------------------------------
    // Audio MMIO — 0x01804000 – 0x01804FFF (4 KB)
    //
    // 8-channel mono audio at 8 kHz.  Channels 0-4: pitched A-law PCM.
    // Channels 5-6: raw 8 kHz A-law single-play.  Channel 7: CELP (still
	// needs to be reverse engineered and isn't implemented in even the
	// toadster172 MAME fork, RE would likely involve decapping or fuzzing).
    // read_ptr / write_ptr are null -> dispatch through handlers.
    // -----------------------------------------------------------------------
    {
        MemoryRegion r;
        r.base          = 0x01804000u;
        r.size          = 0x00001000u; // 4 KB
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = audio_read;
        r.write_handler = audio_write;
        r.ctx           = static_cast<void *>(audio);
        map.push_back(r);
    }

    // -----------------------------------------------------------------------
    // VRAM — 0x03000000 – 0x0300FFFF (64 KB)
    //
    // Leapster display framebuffer.  Backed directly by the Ppu's internal
    // vector via vramPtr().  Both read_ptr and write_ptr point to the same
    // buffer so the CPU can read and write pixel data at full bus speed
    // (direct array index, no MMIO dispatch).  The DMA engine also writes
    // through Bus::write32, which takes this same direct path.
    //
    // The pointer is stable for the lifetime of the Ppu object (the backing
    // vector never reallocates after construction), so storing it here is safe.
    // -----------------------------------------------------------------------
    {
        MemoryRegion r;
        r.base          = 0x03000000u;
        r.size          = 64u * 1024u; // 64 KB
        r.read_ptr      = ppu->vramPtr();
        r.write_ptr     = ppu->vramPtr();
        r.read_handler  = 0;
        r.write_handler = 0;
        r.ctx           = 0;
        map.push_back(r);
    }
	
	// VRAM overflow sink - 0x03010000 - 0x0302FFFF (128 KB)
	// Workaround for a BIOS bug: the clear-screen routine at 0x4007BC32 does
	// pointer arithmetic on the wrong element size (asl #2 instead of asl #1
	// for 16-bit pixels?) and writes 64KB past the end of VRAM. Map as
	// write-only no-op. Only needed for the original 2003 BIOS; later
	// revisions fixed it. Read returns open-bus 0xFF.
	{
		MemoryRegion r;
		r.base          = 0x03010000u;
		r.size          = 0x00020000u; // 128 KB
		r.read_ptr      = 0;
		r.write_ptr     = 0;
		r.read_handler  = 0;
		r.write_handler = 0; // null write handler = silent discard, correct
		r.ctx           = 0;
		map.push_back(r);
	}
	
	// Unknown 4-byte hardware register at 0x0180_0010, zero for now
	// Extended to 0x20 bytes (0x01800010-0x0180002F) to cover the gap before
	// the EEPROM controller at 0x01800030.  MAME also returns 0 for these.
	// Includes 0x01800014 which the BIOS accesses during early init.
	{
        MemoryRegion r;
        r.base          = 0x01800010u;
        r.size          = 0x20u;       // covers 0x10–0x2F
        r.read_ptr      = 0; r.write_ptr = 0;
        r.read_handler  = unk_zero_read; r.write_handler = nop_write; r.ctx = 0;
        map.push_back(r);
    }
	
	// Unknown 4-byte hardware register at 0x0180_0084, zero for now
	{
        MemoryRegion r;
        r.base          = 0x01800084u;
        r.size          = 4u;
        r.read_ptr      = 0; r.write_ptr = 0;
        r.read_handler  = unk_zero_read; r.write_handler = 0; r.ctx = 0;
        map.push_back(r);
    }

    // -----------------------------------------------------------------------
    // LCD controller MMIO — 0x0180'8084 – 0x0180'809B (7 × 32-bit registers)
    //
    // Byte-accumulate / word-flush: four bus-byte writes build one 32-bit
    // register write forwarded to Ppu::lcdWrite.  The LcdMmioCtx struct
    // lives in static storage so it survives beyond this builder call.
    // -----------------------------------------------------------------------
    {
        // Use the file-scope g_lcdCtx so reset_mmio_contexts() can clear it.
        g_lcdCtx.ppu = ppu;
        for (int i = 0; i < 7; ++i) g_lcdCtx.shadow[i] = 0u;

        MemoryRegion r;
        r.base          = 0x01808084u;
        r.size          = 7u * 4u;     // 28 bytes = 7 dword registers
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = lcd_read;
        r.write_handler = lcd_write;
        r.ctx           = static_cast<void *>(&g_lcdCtx);
        map.push_back(r);
    }

    // -----------------------------------------------------------------------
    // DMA engine MMIO — 0x0180'8800 – 0x0180'881B (5 × 32-bit registers)
    //
    // Same byte-accumulate / word-flush pattern.  The Bus back-pointer is
    // intentionally left null here; EmulatorCore must call
    // dmaMmioCtx.bus = &bus after building the map and before starting
    // emulation.  Because the ctx is static, EmulatorCore can reach it via
    // a pointer stored alongside the Ppu and Bus objects.
    //
    // Alternatively Bus.h could expose a setBus() on DmaMmioCtx, but the
    // simplest approach is to store and expose the static ctx pointer from
    // EmulatorCore.  For now the bus pointer is wired by EmulatorCore after
    // map construction.
    // -----------------------------------------------------------------------
    {
        static DmaMmioCtx dmaCtx;
        dmaCtx.ppu = ppu;
        dmaCtx.bus = 0;          // EmulatorCore fills this in after setMap()
        for (int i = 0; i < 5; ++i) dmaCtx.shadow[i] = 0u;
        g_dmaCtx = &dmaCtx;

        MemoryRegion r;
        r.base          = 0x01808800u;
        r.size          = 7u * 4u;     // 28 bytes = 7 dword registers (MAME: 0x0180'8800-0x0180'881B)
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = dma_read;
        r.write_handler = dma_write;
        r.ctx           = static_cast<void *>(&dmaCtx);
        map.push_back(r);
    }

    // -----------------------------------------------------------------------
    // Hardware config register — 0x0180_9004 (4 bytes, read-only)
    // CPU clock divider    — 0x0180_9008 (4 bytes, r/w)
    // -----------------------------------------------------------------------
    {
        MemoryRegion r;
        r.base          = 0x01809004u;
        r.size          = 4u;
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = hwcfg_read;
        r.write_handler = 0;
        r.ctx           = static_cast<void *>(&g_hwCfgCtx);
        map.push_back(r);
    }
    {
        MemoryRegion r;
        r.base          = 0x01809008u;
        r.size          = 4u;          // one 32-bit register (MAME: 0x0180'9008–900B)
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = clkdiv_read;
        r.write_handler = clkdiv_write;
        r.ctx           = static_cast<void *>(&g_clkDivCtx);
        map.push_back(r);
    }

	// Unknown scratch - 0x0180_9080 - _90FF
	
	// Leapster 1 BIOS attempts to write 0x00001104 to 0x01809080 during boot,
	// and Leapster2 BIOS attempts to write 0x00000406 followed by 0x00001302
	// Neither BIOS reads back to those registers so they shouldn't be causing
	// issues, but I will make this region R/W for now.
	{
		MemoryRegion r;
		r.base          = 0x01809080u;
		r.size          = 128u;
		r.read_ptr      = 0;
		r.write_ptr     = 0;
		r.read_handler  = scratch_9080_read;
		r.write_handler = scratch_9080_write;
		r.ctx           = 0;
		map.push_back(r);
	}
	
    // -----------------------------------------------------------------------
    // Unknown B-range registers — 0x0180_B000–B00B (3 × 4 bytes, read-only)
    // -----------------------------------------------------------------------
    {
        MemoryRegion r;
        r.base          = 0x0180B000u;
        r.size          = 4u;
        r.read_ptr      = 0; r.write_ptr = 0;
        r.read_handler  = unk_zero_read; r.write_handler = 0; r.ctx = 0;
        map.push_back(r);
    }
    {
        MemoryRegion r;
        r.base          = 0x0180B004u;
        r.size          = 4u;
        r.read_ptr      = 0; r.write_ptr = 0;
        r.read_handler  = unk_b004_read; r.write_handler = 0; r.ctx = 0;
        map.push_back(r);
    }
    {
        MemoryRegion r;
        r.base          = 0x0180B008u;
        r.size          = 4u;
        r.read_ptr      = 0; r.write_ptr = 0;
        r.read_handler  = unk_b008_read; r.write_handler = 0; r.ctx = 0;
        map.push_back(r);
    }
	
	// Scratch registers - 0x0180_C000 - 0x0180_C0FF
	// BIOS writes 0xCAFE00FF to 0x0180_C000 as a boot sentinel, purpose otherwise unknown
	{
		MemoryRegion r;
		r.base          = 0x0180C000u;
		r.size          = 256u;
		r.read_ptr      = 0;
		r.write_ptr     = 0;
		r.read_handler  = scratch_c000_read;
		r.write_handler = scratch_c000_write;
		r.ctx           = 0;
		map.push_back(r);
	}
	
	// More scratch registers - 0x0180_1000 - 0x0180_10FF
	// BIOS writes 0x00000056 to 0x0180_101C during boot, purpose otherwise unknown
	{
		MemoryRegion r;
		r.base          = 0x01801000u;
		r.size          = 256u;
		r.read_ptr      = 0;
		r.write_ptr     = 0;
		r.read_handler  = scratch_1000_read;
		r.write_handler = scratch_1000_write;
		r.ctx           = 0;
		map.push_back(r);
	}
	
	// More scratch registers - 0x0180_8000 - 0x0180_80FF
	// WHEN WILL THE CONSTANT UNMAPPED READ/WRITES END??
	{
		MemoryRegion r;
		r.base          = 0x01808000u;
		r.size          = 128u;
		r.read_ptr      = 0;
		r.write_ptr     = 0;
		r.read_handler  = scratch_8000_read;
		r.write_handler = scratch_8000_write;
		r.ctx           = 0;
		map.push_back(r);
	}
	
	// More scratch registers - 0x0180_80A0 - 0x0180_81FF
	// We are inches away from the finish line, I cant give up now
	{
		MemoryRegion r;
		r.base          = 0x018080a0u;
		r.size          = 352u;
		r.read_ptr      = 0;
		r.write_ptr     = 0;
		r.read_handler  = scratch_80a0_read;
		r.write_handler = scratch_80a0_write;
		r.ctx           = 0;
		map.push_back(r);
	}

    // -----------------------------------------------------------------------
    // Timer registers + UART — 0x0180_D000 – 0x0180_D8FF
    // Three timers at D084/D400/D800; UART at D510/D514.
    // -----------------------------------------------------------------------
    {
        MemoryRegion r;
        r.base          = TIMER_BASE;
        r.size          = 0x900u;   // 0x900 bytes covers all three timer banks
        r.read_ptr      = 0;
        r.write_ptr     = 0;
        r.read_handler  = timer_read;
        r.write_handler = timer_write;
        r.ctx           = static_cast<void *>(&g_timerCtx);
        map.push_back(r);
    }

    // -----------------------------------------------------------------------
    // Main RAM — 0x3C000000 - 0x3C1FFFFF = 2 MB for OG models
    //
    // Backed directly by the Ram object's internal buffer.  The buffer is
    // guaranteed to be at least ram_size bytes (Ram constructor sets that).
    // Both read_ptr and write_ptr point to the same buffer — RAM is R/W.
    // -----------------------------------------------------------------------
    {
        MemoryRegion r;
        r.base          = 0x3C000000u; // Ram::BASE
        r.size          = ram_size;
        r.read_ptr      = ram;
        r.write_ptr     = ram;
        r.read_handler  = 0;
        r.write_handler = 0;
        r.ctx           = 0;
        map.push_back(r);
    }
	
    

    // -----------------------------------------------------------------------
    // BIOS ROM low alias — 0x00000000–0x007FFFFF (8 MB window, read-only)
    //
    // MAME maps: map(0x00000000, 0x007fffff).mirror(0x40000000).rom()
    // The physical ROM is only 2 MB, so accesses beyond that wrap modulo
    // rom_size via rom_mirror_read().  The BIOS generates pointers into this
    // window from code running at 0x40xxxxxx (e.g. 0x00489B60 from an ASL).
    //
    // We use an MMIO handler (not a direct read_ptr) so the wrap can happen
    // transparently.  Writes are silently discarded (write_handler null).
    // -----------------------------------------------------------------------
    {
        g_romMirrorCtx.data = rom;
        g_romMirrorCtx.size = rom_size;
        MemoryRegion r;
        r.base          = 0x00000000u;
        r.size          = 0x00800000u; // 8 MB — matches MAME's full window
        r.read_ptr      = 0;           // use handler for mirrored wrap
        r.write_ptr     = 0;           // read-only
        r.read_handler  = rom_mirror_read;
        r.write_handler = 0;
        r.ctx           = &g_romMirrorCtx;
        map.push_back(r);
    }
	
	// BIOS ROM mirror - mirrors from 0x00000000 + rom_size to
	// 0x40000000 + rom_size
	{
        MemoryRegion r;
        r.base          = 0x40000000u; // ARCTangent reset vector base
        r.size          = rom_size;
        r.read_ptr      = const_cast<uint8_t *>(rom);
        r.write_ptr     = 0;           // read-only
        r.read_handler  = 0;
        r.write_handler = 0;
        r.ctx           = 0;
        map.push_back(r);
    }

    // -----------------------------------------------------------------------
    // Cartridge ROM — 0x80000000 – 0x80FFFFFF (16 MB window, read-only)
    //
    // Leapster cartridges are flash ROM chips mapped here by the SoC.
    // Writes are silently discarded (write_ptr null, no write_handler).
    // If no cartridge is loaded (cart == null) this region is simply not
    // added, so reads return open-bus 0xFF from Bus::read8.
    //
    // The visible window is capped at CART_MAX_SIZE (16 MB) regardless of
    // the physical ROM size.  If the image is smaller than the window only
    // the populated bytes are mapped; the rest remains open-bus.
    // -----------------------------------------------------------------------
    if (cart && cart_size > 0) {
        MemoryRegion r;
        r.base          = CART_BASE;                          // 0x80000000
        r.size          = (cart_size < CART_MAX_SIZE)
                            ? cart_size
                            : CART_MAX_SIZE;                  // cap at 16 MB
        r.read_ptr      = const_cast<uint8_t *>(cart);
        r.write_ptr     = 0;                                  // read-only
        r.read_handler  = 0;
        r.write_handler = 0;
        r.ctx           = 0;
        map.push_back(r);
    }
	
	// I have no idea why both LeapPCX and the MAME fork will do an unmapped
	// read from address 0xB5F4404C at the same PC = 0x4004B8A2, but I will
	// map the 64 KB block it is in to 0 while the rest of open bus returns 0xFF.
	// Maybe this is where something exclusive to the dev board would be mapped?
	//
	// NOTE: this block previously left read_handler/read_ptr both null, which
	// actually fell through to the generic "matched region, no handler" case
	// in Bus::read8 and returned 0xFF (open bus) — the exact opposite of what
	// the comment above says and of what MAME does.  MAME never installs
	// anything at this address, so its address_map's default unmap_value (0,
	// since unmap_value_high() is never called in leapster.cpp) is what
	// actually gets returned.  Use unk_zero_read so we genuinely return 0.
	
	{
        MemoryRegion r;
        r.base          = 0xB5F40000u;
        r.size          = 65536u;
        r.read_ptr      = 0; r.write_ptr = 0;
        r.read_handler  = unk_zero_read; r.write_handler = nop_write; r.ctx = 0;
        map.push_back(r);
    }
	
	// Possibly more dev-board-only stuff. Seems to only read from 0xE0000100 if
	// a cartridge is installed...
	//
	// Same bug as the 0xB5F40000 block above: null read_handler/read_ptr was
	// silently returning 0xFF (open-bus fallback) instead of the 0 that MAME's
	// unmapped address_map space actually returns.  This is the prime suspect
	// for the cart-boot BIOS failure, since this region is only probed when a
	// cartridge is installed and the BIOS likely branches on seeing a nonzero
	// value here.  Fixed to genuinely return 0, matching MAME.
	{
        MemoryRegion r;
        r.base          = 0xE0000000u;
        r.size          = 65536u;
        r.read_ptr      = 0; r.write_ptr = 0;
        r.read_handler  = unk_zero_read; r.write_handler = nop_write; r.ctx = 0;
        map.push_back(r);
    }
	
    map.push_back(REGION_END);
    return map;
}


// ===========================================================================
// build_leapster_2005_map
//
// 2005 revision is believed hardware-identical to 2003 at the register level.
// Delegates to the 2003 builder for now.  If hardware differences are found
// (different MMIO base addresses, extra registers, etc.), copy the 2003
// builder body here and modify as needed rather than adding conditionals.
// ===========================================================================
std::vector<MemoryRegion> build_leapster_2005_map(
    uint8_t       *ram,  uint32_t ram_size,
    const uint8_t *rom,  uint32_t rom_size,
    AudioDevice   *audio,
    DisplayDevice *display,
    const uint8_t *cart, uint32_t cart_size)
{
    return build_leapster_2003_map(
        ram, ram_size, rom, rom_size, audio, display, cart, cart_size);
}


// ===========================================================================
// build_lmax_map
//
// L-Max adds composite TV-out.  Until the TV-out MMIO range is known this
// is identical to the 2003 map.  When the register range is confirmed:
//   1. Add it as a push_back before the REGION_END line below.
//   2. Pass a TvOutDevice* parameter to this function.
//   3. Update the declaration in Bus.h to match.
// ===========================================================================
std::vector<MemoryRegion> build_lmax_map(
    uint8_t       *ram,  uint32_t ram_size,
    const uint8_t *rom,  uint32_t rom_size,
    AudioDevice   *audio,
    DisplayDevice *display,
    const uint8_t *cart, uint32_t cart_size)
{
    // Start from the 2003 base map, then append L-Max-specific regions.
    std::vector<MemoryRegion> map = build_leapster_2003_map(
        ram, ram_size, rom, rom_size, audio, display, cart, cart_size);

    // Remove the sentinel the base builder appended so we can add more regions.
    map.pop_back();

    // TODO: push TV-out MMIO region here once address range is confirmed.
    // map.push_back({ 0xXXXXXXXXu, size, 0, 0, read_fn, write_fn, tvOutPtr });

    map.push_back(REGION_END);
    return map;
}

// ===========================================================================
// build_lstrtv_map
//
// Leapster TV is a home console version of the Leapster and supported 2 controllers.
// Until player 2 controller MMIO is known this is identical to the 2003 map.
// ===========================================================================
std::vector<MemoryRegion> build_lstrtv_map(
    uint8_t       *ram,  uint32_t ram_size,
    const uint8_t *rom,  uint32_t rom_size,
    AudioDevice   *audio,
    DisplayDevice *display,
    const uint8_t *cart, uint32_t cart_size)
{
    // Start from the 2003 base map, then append Leapster TV-specific regions.
    std::vector<MemoryRegion> map = build_leapster_2003_map(
        ram, ram_size, rom, rom_size, audio, display, cart, cart_size);

    // Remove the sentinel the base builder appended so we can add more regions.
    map.pop_back();

    // TODO: push 2P controller MMIO region here once address range is confirmed.
    // map.push_back({ 0xXXXXXXXXu, size, 0, 0, read_fn, write_fn, tvOutPtr });

    map.push_back(REGION_END);
    return map;
}


// ===========================================================================
// build_leapster2_map
//
// Leapster 2 adds USB and SD card MMIO, and uses 16 MB RAM at the same base
// address.  Same pattern as L-Max above -- extends the 2003 base map.
// ===========================================================================
std::vector<MemoryRegion> build_leapster2_map(
    uint8_t       *ram,  uint32_t ram_size,
    const uint8_t *rom,  uint32_t rom_size,
    AudioDevice   *audio,
    DisplayDevice *display,
    const uint8_t *cart, uint32_t cart_size)
{
    std::vector<MemoryRegion> map = build_leapster_2003_map(
        ram, ram_size, rom, rom_size, audio, display, cart, cart_size);

    map.pop_back(); // remove sentinel before appending
	
	// Extended ram occupies 0x3C200000 - 0x3FFFFFFF = up to 62 MB more RAM
	// than OG models. However the most RAM ever used in a retail Leapster
	// was 16 MB total in the Leapster 2.
	{
		MemoryRegion r;
		r.base = 0x3C200000u;
		r.size = ram_size - (2u * 1024u * 1024u);
		r.read_ptr = ram + (2u * 1024u * 1024u);
		r.write_ptr = ram + (2u * 1024u * 1024u);
		r.read_handler  = 0;
        r.write_handler = 0;
        r.ctx           = 0;
        map.push_back(r);
	}
	
	// Presumably Leapster 2-exclusive registers
	// Leapster 2 attempts to write to 0x01808020 right after boot, maybe that is the SD or USB control register
	
	
	// Presumably Leapster 2-exclusive registers
	// Leapster 2 attempts to write to 0x01808180 right after I added the block above, maybe that is more SD or USB control registers
	/*{
		MemoryRegion r;
		r.base          = 0x01808100u;
		r.size          = 256u;
		r.read_ptr      = 0;
		r.write_ptr     = 0;
		r.read_handler  = scratch_8100_read;
		r.write_handler = scratch_8100_write;
		r.ctx           = 0;
		map.push_back(r);
	}*/

    // TODO: push USB MMIO region here once address range is confirmed.
    // map.push_back({ 0xXXXXXXXXu, size, 0, 0, read_fn, write_fn, usbPtr });

    // TODO: push SD card MMIO region here once address range is confirmed.
    // map.push_back({ 0xXXXXXXXXu, size, 0, 0, read_fn, write_fn, sdPtr });

    map.push_back(REGION_END);
    return map;
}


// ===========================================================================
// Bus implementation
// ===========================================================================

Bus::Bus()
    : m_unmappedFn(0)
    , m_unmappedCtx(0)
    , m_romPtr(0),       m_romBase(0),       m_romSize(0)
    , m_romMirrorPtr(0), m_romMirrorBase(0), m_romMirrorSize(0)
    , m_ramPtr(0),       m_ramBase(0),       m_ramSize(0)
    , m_extRamPtr(0),    m_extRamBase(0),    m_extRamSize(0)
    , m_cartPtr(0),      m_cartBase(0),      m_cartSize(0)
{}

void Bus::setMap(const std::vector<MemoryRegion> &regions)
{
    m_regions = regions;

    // Reset all fast-path slots before scanning.
    m_romPtr       = 0; m_romBase       = 0; m_romSize       = 0;
    m_romMirrorPtr = 0; m_romMirrorBase = 0; m_romMirrorSize = 0;
    m_ramPtr       = 0; m_ramBase       = 0; m_ramSize       = 0;
    m_extRamPtr    = 0; m_extRamBase    = 0; m_extRamSize    = 0;
    m_cartPtr      = 0; m_cartBase      = 0; m_cartSize      = 0;

    // Walk the new map and latch the five well-known direct regions.
    // We identify them by base address, matching the constants used in the
    // map builders.  read_ptr non-null confirms it's a direct (non-MMIO) region.
    for (size_t i = 0; i < regions.size(); ++i) {
        const MemoryRegion &r = regions[i];
        if (r.base == 0xFFFFFFFFu) break;
        if (!r.read_ptr) continue; // skip MMIO regions

        switch (r.base) {
		case 0x3C000000u: // Main RAM
            m_ramPtr  = r.write_ptr; // write_ptr for writable fast-path
            m_ramBase = r.base;
            m_ramSize = r.size;
            break;
        case 0x40000000u: // BIOS ROM primary
            m_romPtr  = r.read_ptr;
            m_romBase = r.base;
            m_romSize = r.size;
            break;
		case 0x80000000u: // Cartridge ROM
            m_cartPtr  = r.read_ptr;
            m_cartBase = r.base;
            m_cartSize = r.size;
            break;
        case 0x3C200000u: // Extended RAM (Leapster 2)
            m_extRamPtr  = r.write_ptr;
            m_extRamBase = r.base;
            m_extRamSize = r.size;
            break;
        
		case 0x00000000u: // BIOS ROM mirror
            m_romMirrorPtr  = r.read_ptr;
            m_romMirrorBase = r.base;
            m_romMirrorSize = r.size;
            break;
        default:
            break;
        }
    }
}

// ---------------------------------------------------------------------------
// Helpers — inline range checks used by every fast-path
// ---------------------------------------------------------------------------
#define IN_RANGE(addr, base, size) \
    (static_cast<uint32_t>((addr) - (base)) < (size))

// ---------------------------------------------------------------------------
// read8
//
// Fast-path order: ROM primary → ROM mirror → main RAM → ext RAM → cart
// Fall through to region walk only if none match.
// ---------------------------------------------------------------------------
uint8_t Bus::read8(uint32_t addr)
{
	// Main RAM (0x3C000000)
    if (m_ramPtr && IN_RANGE(addr, m_ramBase, m_ramSize))
        return m_ramPtr[addr - m_ramBase];
	
    // BIOS ROM (0x40000000)
    if (m_romPtr && IN_RANGE(addr, m_romBase, m_romSize))
        return m_romPtr[addr - m_romBase];
	
	// Cartridge ROM (0x80000000)
    if (m_cartPtr && IN_RANGE(addr, m_cartBase, m_cartSize))
        return m_cartPtr[addr - m_cartBase];
	
	// Extended RAM (0x3C200000, Leapster 2 only)
    if (m_extRamPtr && IN_RANGE(addr, m_extRamBase, m_extRamSize))
        return m_extRamPtr[addr - m_extRamBase];

	// BIOS ROM mirror (0x00000000)
    if (m_romMirrorPtr && IN_RANGE(addr, m_romMirrorBase, m_romMirrorSize))
        return m_romMirrorPtr[addr - m_romMirrorBase];

    // Region walk — MMIO and anything else
    for (size_t i = 0; i < m_regions.size(); ++i) {
        const MemoryRegion &r = m_regions[i];
        if (r.base == 0xFFFFFFFFu) break;
        if (!r.contains(addr))     continue;

        if (r.read_ptr)
            return r.read_ptr[addr - r.base];

        if (r.read_handler)
            return r.read_handler(addr, r.ctx);

        return 0xFF;
    }

    if (m_unmappedFn)
        m_unmappedFn(m_unmappedCtx, addr, false, 0x00);
    return 0xFF; // open bus — Leapster hardware returns 0 for unmapped reads
}

// ---------------------------------------------------------------------------
// write8
//
// Fast-path order: main RAM → ext RAM
// ROM and cart are never writable; fall through to region walk for MMIO.
// ---------------------------------------------------------------------------
void Bus::write8(uint32_t addr, uint8_t val)
{
    // Main RAM (0x3C000000)
    if (m_ramPtr && IN_RANGE(addr, m_ramBase, m_ramSize)) {
        m_ramPtr[addr - m_ramBase] = val;
        return;
    }

    // Extended RAM (0x3C200000, Leapster 2 only)
    if (m_extRamPtr && IN_RANGE(addr, m_extRamBase, m_extRamSize)) {
        m_extRamPtr[addr - m_extRamBase] = val;
        return;
    }

    // Region walk — MMIO, and silently drop writes to ROM/cart
    for (size_t i = 0; i < m_regions.size(); ++i) {
        MemoryRegion &r = m_regions[i];
        if (r.base == 0xFFFFFFFFu) break;
        if (!r.contains(addr))     continue;

        if (r.write_ptr) {
            r.write_ptr[addr - r.base] = val;
            return;
        }

        if (r.write_handler) {
            r.write_handler(addr, val, r.ctx);
            return;
        }

        return; // read-only region (ROM/cart) — silently discard
    }

    if (m_unmappedFn)
        m_unmappedFn(m_unmappedCtx, addr, true, val);
}

// ---------------------------------------------------------------------------
// read16 / read32 — bypass the byte-compose loop for the hot direct regions.
//
// For ROM, RAM, ext RAM, and cart we can do a single unaligned-safe LE load
// directly from the pointer instead of calling read8 twice/four times.
// MMIO regions still go through read8 (byte granularity required).
// ---------------------------------------------------------------------------
uint16_t Bus::read16(uint32_t addr)
{
    uint32_t a = addr & 0xFFFFFFFEu;

    if (m_romPtr && IN_RANGE(a, m_romBase, m_romSize - 1u)) {
        const uint8_t *p = m_romPtr + (a - m_romBase);
        return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
    }
    if (m_romMirrorPtr && IN_RANGE(a, m_romMirrorBase, m_romMirrorSize - 1u)) {
        const uint8_t *p = m_romMirrorPtr + (a - m_romMirrorBase);
        return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
    }
    if (m_ramPtr && IN_RANGE(a, m_ramBase, m_ramSize - 1u)) {
        const uint8_t *p = m_ramPtr + (a - m_ramBase);
        return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
    }
    if (m_extRamPtr && IN_RANGE(a, m_extRamBase, m_extRamSize - 1u)) {
        const uint8_t *p = m_extRamPtr + (a - m_extRamBase);
        return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
    }
    if (m_cartPtr && IN_RANGE(a, m_cartBase, m_cartSize - 1u)) {
        const uint8_t *p = m_cartPtr + (a - m_cartBase);
        return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
    }

    return  static_cast<uint16_t>(read8(a))
         | (static_cast<uint16_t>(read8(a + 1)) << 8);
}

uint32_t Bus::read32(uint32_t addr)
{
    uint32_t a = addr & 0xFFFFFFFCu;

    if (m_romPtr && IN_RANGE(a, m_romBase, m_romSize - 3u)) {
        const uint8_t *p = m_romPtr + (a - m_romBase);
        return  static_cast<uint32_t>(p[0])
             | (static_cast<uint32_t>(p[1]) << 8)
             | (static_cast<uint32_t>(p[2]) << 16)
             | (static_cast<uint32_t>(p[3]) << 24);
    }
    if (m_romMirrorPtr && IN_RANGE(a, m_romMirrorBase, m_romMirrorSize - 3u)) {
        const uint8_t *p = m_romMirrorPtr + (a - m_romMirrorBase);
        return  static_cast<uint32_t>(p[0])
             | (static_cast<uint32_t>(p[1]) << 8)
             | (static_cast<uint32_t>(p[2]) << 16)
             | (static_cast<uint32_t>(p[3]) << 24);
    }
    if (m_ramPtr && IN_RANGE(a, m_ramBase, m_ramSize - 3u)) {
        const uint8_t *p = m_ramPtr + (a - m_ramBase);
        return  static_cast<uint32_t>(p[0])
             | (static_cast<uint32_t>(p[1]) << 8)
             | (static_cast<uint32_t>(p[2]) << 16)
             | (static_cast<uint32_t>(p[3]) << 24);
    }
    if (m_extRamPtr && IN_RANGE(a, m_extRamBase, m_extRamSize - 3u)) {
        const uint8_t *p = m_extRamPtr + (a - m_extRamBase);
        return  static_cast<uint32_t>(p[0])
             | (static_cast<uint32_t>(p[1]) << 8)
             | (static_cast<uint32_t>(p[2]) << 16)
             | (static_cast<uint32_t>(p[3]) << 24);
    }
    if (m_cartPtr && IN_RANGE(a, m_cartBase, m_cartSize - 3u)) {
        const uint8_t *p = m_cartPtr + (a - m_cartBase);
        return  static_cast<uint32_t>(p[0])
             | (static_cast<uint32_t>(p[1]) << 8)
             | (static_cast<uint32_t>(p[2]) << 16)
             | (static_cast<uint32_t>(p[3]) << 24);
    }

    return  static_cast<uint32_t>(read8(a))
         | (static_cast<uint32_t>(read8(a + 1)) << 8)
         | (static_cast<uint32_t>(read8(a + 2)) << 16)
         | (static_cast<uint32_t>(read8(a + 3)) << 24);
}

// ---------------------------------------------------------------------------
// write16 / write32 — direct pointer fast-path for RAM regions only.
// ---------------------------------------------------------------------------
void Bus::write16(uint32_t addr, uint16_t val)
{
    uint32_t a = addr & 0xFFFFFFFEu;

    if (m_ramPtr && IN_RANGE(a, m_ramBase, m_ramSize - 1u)) {
        uint8_t *p = m_ramPtr + (a - m_ramBase);
        p[0] = static_cast<uint8_t>(val);
        p[1] = static_cast<uint8_t>(val >> 8);
        return;
    }
    if (m_extRamPtr && IN_RANGE(a, m_extRamBase, m_extRamSize - 1u)) {
        uint8_t *p = m_extRamPtr + (a - m_extRamBase);
        p[0] = static_cast<uint8_t>(val);
        p[1] = static_cast<uint8_t>(val >> 8);
        return;
    }

    write8(a,     static_cast<uint8_t>(val));
    write8(a + 1, static_cast<uint8_t>(val >> 8));
}

void Bus::write32(uint32_t addr, uint32_t val)
{
    uint32_t a = addr & 0xFFFFFFFCu;

    if (m_ramPtr && IN_RANGE(a, m_ramBase, m_ramSize - 3u)) {
        uint8_t *p = m_ramPtr + (a - m_ramBase);
        p[0] = static_cast<uint8_t>(val);
        p[1] = static_cast<uint8_t>(val >> 8);
        p[2] = static_cast<uint8_t>(val >> 16);
        p[3] = static_cast<uint8_t>(val >> 24);
        return;
    }
    if (m_extRamPtr && IN_RANGE(a, m_extRamBase, m_extRamSize - 3u)) {
        uint8_t *p = m_extRamPtr + (a - m_extRamBase);
        p[0] = static_cast<uint8_t>(val);
        p[1] = static_cast<uint8_t>(val >> 8);
        p[2] = static_cast<uint8_t>(val >> 16);
        p[3] = static_cast<uint8_t>(val >> 24);
        return;
    }

    write8(a,     static_cast<uint8_t>(val));
    write8(a + 1, static_cast<uint8_t>(val >> 8));
    write8(a + 2, static_cast<uint8_t>(val >> 16));
    write8(a + 3, static_cast<uint8_t>(val >> 24));
}