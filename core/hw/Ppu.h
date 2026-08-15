#ifndef PPU_H
#define PPU_H

// ---------------------------------------------------------------------------
// Ppu — Leapster display controller.
//
// Hardware facts (from MAME fork, toadster172 April 2026):
//   Resolution   : 160 × 160, CSTN panel
//   VRAM         : 64 KB at bus address 0x03000000
//   Pixel fmts   : RGB444 packed (mode 4, 2 pixels / 3 bytes)
//                  RGB332         (mode 3, 1 byte / pixel)
//   Palette      : 2048 xRGB-444 entries, loaded via AUX register 0x1A,
//                  big-endian, auto-incrementing write pointer.
//   LCD MMIO     : 0x0180'8084 – 0x0180'809B  (7 × 32-bit word offsets 0-6)
//   DMA MMIO     : 0x0180'8800 – 0x0180'881B  (5 × 32-bit word offsets 0-4)
//   DMA IRQ      : 0x12 (raised when transfer with command 0x1B completes)
//
// renderFrame() is called once per emulated frame by EmulatorCore and returns
// a pointer to an internal W×H ARGB8888 buffer that EmulatorCore forwards to
// the Qt display widget via a signal.
// ---------------------------------------------------------------------------

#include <cstdint>
#include <vector>

// GCC 4.9 has <functional> — use it for the IRQ callback so callers can bind
// any callable (lambda, member fn via std::bind, plain fn ptr, etc.)
#include <functional>

// Forward-declare Bus so the DMA handler can copy data without a circular
// dependency.  Bus.h includes Ppu.h, so we must NOT include Bus.h here.
class Bus;

// ---------------------------------------------------------------------------
// IrqCallback — signature expected by Ppu for raising a CPU interrupt.
// The single int argument is the IRQ line number (e.g. 0x12 for DMA done).
// ---------------------------------------------------------------------------
typedef std::function<void(int)> IrqCallback;

class Ppu
{
public:
    static const int W = 160;
    static const int H = 160;

    // -----------------------------------------------------------------------
    // Construction / reset
    // -----------------------------------------------------------------------

    // irqCallback may be an empty std::function (default).
    // EmulatorCore must set it before the emulation loop starts so DMA
    // completion raises the correct CPU interrupt line.
    explicit Ppu(IrqCallback irqCallback = IrqCallback());

    // Provide or replace the IRQ callback after construction.
    void setIrqCallback(IrqCallback cb) { m_irqCallback = cb; }

    // Clear all state to power-on defaults.
    void reset();

    // -----------------------------------------------------------------------
    // VRAM bus interface — called by Bus::read8 / write8 for 0x03000000 range.
    // -----------------------------------------------------------------------
    uint8_t readVram (uint32_t offset) const;
    void    writeVram(uint32_t offset, uint8_t val);

    // Direct pointer to the internal VRAM buffer — used by Bus map builders
    // to wire VRAM as a direct (non-MMIO) region for zero-overhead CPU access.
    // The pointer is stable for the lifetime of the Ppu object; the vector
    // never reallocates after construction.
    uint8_t *vramPtr() { return m_vram.data(); }

    // -----------------------------------------------------------------------
    // LCD MMIO — 0x0180'8084 – 0x0180'809B
    //
    //   offset  address        description
    //   ------  -----------    -------------------------------------------
    //     0     0x0180'8084    Unknown (written once on init, never read)
    //     1     0x0180'8088    Framebuffer base (byte offset into VRAM)
    //     2     0x0180'808C    Display stride   (bytes per scanline)
    //     3     0x0180'8090    Display format register
    //                           bit 31  : display enable
    //                           bits[30:0]: mode (3 = RGB332, 4 = RGB444)
    //     4     0x0180'8094    Unknown
    //     5     0x0180'8098    Never written (always reads 0)
    //     6     0x0180'809B    Unknown (written once on init, never read)
    //
    // offset is the 32-bit word index (addr - 0x0180'8084) >> 2.
    // -----------------------------------------------------------------------
    uint32_t lcdRead (uint32_t offset) const;
    void     lcdWrite(uint32_t offset, uint32_t data);

    // -----------------------------------------------------------------------
    // DMA MMIO — 0x0180'8800 – 0x0180'881B
    //
    //   offset  address        description
    //   ------  -----------    -------------------------------------------
    //     0     0x0180'8800    Command register.  Write 0x1B to trigger DMA.
    //     1     0x0180'8804    DMA source address (CPU bus address)
    //     2     0x0180'8808    DMA stride in 32-bit words (per scanline)
    //     3     0x0180'880C    DMA scanline count
    //     4     0x0180'8810    DMA start offset (byte offset from VRAM base)
    //
    // When command 0x1B is written:
    //   dst = 0x0300'0000 + m_framebufferBase + m_dmaStartOffset
    //   src = m_dmaSrcAddr
    //   for scanlineCount scanlines:
    //       copy dmaStride dwords from src to dst, then advance both by
    //       (dmaStride * 4) bytes.
    //   then raise IRQ 0x12 via the registered IrqCallback.
    //
    // bus is forwarded by the Bus MMIO glue so the DMA engine can read/write
    // arbitrary CPU-bus addresses (src may be anywhere — RAM, ROM, cart).
    // -----------------------------------------------------------------------
    uint32_t dmaRead (uint32_t offset) const;
    void     dmaWrite(uint32_t offset, uint32_t data, Bus *bus);

    // -----------------------------------------------------------------------
    // AUX register 0x1A — palette write (auto-incrementing pointer).
    //
    // Encoding of the 32-bit AUX word written by the CPU:
    //   bits [14:12]  R (3-bit)
    //   bits [11:8]   G (4-bit)
    //   bits [7:4]    B (4-bit)
    //   bits [3:0]    ignored (reserved / always 0 on MAME writes)
    //
    // Each call stores the raw word into m_1aData[ptr & 0x7FF], expands the
    // channels to 8-bit ARGB8888, stores the result in m_palette[], then
    // increments m_palettePointer.  The pointer wraps at 2048.
    // -----------------------------------------------------------------------
    void auxPaletteWrite(uint32_t data);

    // -----------------------------------------------------------------------
    // Rendering — called once per frame by EmulatorCore.
    // Returns pointer to the internal W*H uint32_t ARGB8888 array.
    // Valid until the next call to renderFrame().
    // -----------------------------------------------------------------------
    const uint32_t* renderFrame();

private:
    // -----------------------------------------------------------------------
    // VRAM
    // -----------------------------------------------------------------------
    static const uint32_t VRAM_SIZE = 64u * 1024u;
    std::vector<uint8_t>  m_vram;    // 64 KB raw VRAM backing store

    // -----------------------------------------------------------------------
    // Framebuffer output
    // -----------------------------------------------------------------------
    std::vector<uint32_t> m_frame;   // W * H ARGB8888 output buffer

    // -----------------------------------------------------------------------
    // LCD controller registers
    // -----------------------------------------------------------------------
    uint32_t m_framebufferBase;  // byte offset from VRAM start (LCD offset 1)
    uint32_t m_stride;           // bytes per scanline             (LCD offset 2)
    uint32_t m_displayFormat;    // bit31=enable, bits[30:0]=mode  (LCD offset 3)

    // -----------------------------------------------------------------------
    // Palette (AUX 0x1A)
    //   m_1aData   : raw 32-bit words as written by the CPU (2048 entries)
    //   m_palette  : expanded ARGB8888 for renderFrame() (2048 entries)
    //   m_palettePointer : auto-incrementing write index (wraps at 2048)
    // -----------------------------------------------------------------------
    static const int PALETTE_SIZE = 2048;
    uint32_t m_1aData[PALETTE_SIZE];
    uint32_t m_palette[PALETTE_SIZE];
    int      m_palettePointer;

    // -----------------------------------------------------------------------
    // DMA engine registers
    // -----------------------------------------------------------------------
    uint32_t m_dmaSrcAddr;       // source bus address
    uint32_t m_dmaStride;        // transfer width in 32-bit dwords per scanline
    uint32_t m_dmaScanlineCount; // number of scanlines to copy
    uint32_t m_dmaStartOffset;   // byte offset from (VRAM base + framebufferBase)

    // -----------------------------------------------------------------------
    // IRQ dispatch
    // -----------------------------------------------------------------------
    IrqCallback m_irqCallback;

    // -----------------------------------------------------------------------
    // Internal channel expansion helpers (inline, header-only)
    // -----------------------------------------------------------------------

    // Expand a 3-bit channel to 8 bits by replicating upper bits into lower.
    // MAME pal3bit: (val << 5) | (val << 2) | (val >> 1)
    static uint8_t expand3to8(uint8_t v) {
        v &= 0x07u;
        return static_cast<uint8_t>((v << 5) | (v << 2) | (v >> 1));
    }

    // Expand a 4-bit channel to 8 bits.
    // MAME pal4bit: (val << 4) | val
    static uint8_t expand4to8(uint8_t v) {
        v &= 0x0Fu;
        return static_cast<uint8_t>((v << 4) | v);
    }

    // Pack 8-bit R, G, B into opaque ARGB8888.
    static uint32_t argb(uint8_t r, uint8_t g, uint8_t b) {
        return 0xFF000000u
             | (static_cast<uint32_t>(r) << 16)
             | (static_cast<uint32_t>(g) << 8)
             |  static_cast<uint32_t>(b);
    }
};

#endif // PPU_H
