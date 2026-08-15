#include "Ppu.h"
#include "Bus.h"   // needed for dmaWrite — Bus::read32/write32

#include <algorithm> // std::fill
#include <cstring>   // std::memset

// ===========================================================================
// Construction / reset
// ===========================================================================

Ppu::Ppu(IrqCallback irqCallback)
    : m_vram          (VRAM_SIZE,       0x00u)
    , m_frame         (W * H,           0xFF000000u) // opaque black
    , m_framebufferBase(0u)
    , m_stride         (0u)
    , m_displayFormat  (0u)
    , m_palettePointer (0)
    , m_dmaSrcAddr     (0u)
    , m_dmaStride      (0u)
    , m_dmaScanlineCount(0u)
    , m_dmaStartOffset (0u)
    , m_irqCallback    (irqCallback)
{
    std::memset(m_1aData,  0, sizeof(m_1aData));
    std::memset(m_palette, 0, sizeof(m_palette));
}

void Ppu::reset()
{
    std::fill(m_vram.begin(),  m_vram.end(),  0x00u);
    std::fill(m_frame.begin(), m_frame.end(), 0xFF000000u);

    m_framebufferBase  = 0u;
    m_stride           = 0u;
    m_displayFormat    = 0u;

    m_palettePointer   = 0;
    std::memset(m_1aData,  0, sizeof(m_1aData));
    std::memset(m_palette, 0, sizeof(m_palette));

    m_dmaSrcAddr       = 0u;
    m_dmaStride        = 0u;
    m_dmaScanlineCount = 0u;
    m_dmaStartOffset   = 0u;
}

// ===========================================================================
// VRAM bus interface
// ===========================================================================

uint8_t Ppu::readVram(uint32_t offset) const
{
    if (offset < VRAM_SIZE)
        return m_vram[offset];
    return 0xFFu; // open-bus beyond VRAM
}

void Ppu::writeVram(uint32_t offset, uint8_t val)
{
    if (offset < VRAM_SIZE)
        m_vram[offset] = val;
}

// ===========================================================================
// LCD MMIO  (0x0180'8084 – 0x0180'809B, word offsets 0-6)
// ===========================================================================

uint32_t Ppu::lcdRead(uint32_t offset) const
{
    switch (offset)
    {
        case 0:  break;                   // written once on init, never read
        case 1:  return m_framebufferBase;
        case 2:  return m_stride;
        case 3:  return m_displayFormat;
        case 4:  break;                   // purpose unknown
        case 5:  break;                   // never written
        case 6:  break;                   // written once on init, never read
        default: break;
    }
    return 0u;
}

void Ppu::lcdWrite(uint32_t offset, uint32_t data)
{
    switch (offset)
    {
        case 0:
            // Written once during LCD init (backlight enable? chip-select?).
            // Ignore for now; store nowhere — matches MAME behaviour.
            return;

        case 1:
            m_framebufferBase = data;
            return;

        case 2:
            m_stride = data;
            return;

        case 3:
            // bit 31   : display enable
            // bits[30:0]: mode — 4 = RGB444 packed, 3 = RGB332
            // MAME had a fatalerror here for unsupported modes; we log-less
            // and store, matching "silent unknown" policy for stubs.
            m_displayFormat = data;
            return;

        case 4:
        case 5:
        case 6:
            // Unknown / reserved — silently discard.
            return;

        default:
            return;
    }
}

// ===========================================================================
// DMA MMIO  (0x0180'8800 – 0x0180'881B, word offsets 0-4)
// ===========================================================================

uint32_t Ppu::dmaRead(uint32_t offset) const
{
    // MAME returns 0 for all DMA reads.
    (void)offset;
    return 0u;
}

// ---------------------------------------------------------------------------
// dmaWrite — the main DMA engine.
//
// Command 0x1B (offset 0):
//   dst  = VRAM base (0x0300'0000) + m_framebufferBase + m_dmaStartOffset
//   src  = m_dmaSrcAddr
//
//   Outer loop: m_dmaScanlineCount scanlines.
//   Inner loop: m_dmaStride 32-bit dwords per scanline.
//     Each dword is fetched from the CPU bus via Bus::read32(src) and
//     written via Bus::write32(dst), then both pointers advance by 4 bytes.
//   After all scanlines: raise IRQ 0x12.
//
// Offsets 1-4 simply latch the corresponding register.
// ---------------------------------------------------------------------------

void Ppu::dmaWrite(uint32_t offset, uint32_t data, Bus *bus)
{
    switch (offset)
    {
        case 0:
        {
            if (data == 0x1Bu)
            {
                // Both src and dst are CPU-bus addresses.  The destination
                // starts at VRAM physical base + framebuffer base + start
                // offset, same formula as MAME.
                uint32_t dmaDst = 0x03000000u
                                + m_framebufferBase
                                + m_dmaStartOffset;
                uint32_t dmaSrc = m_dmaSrcAddr;

                for (uint32_t i = 0; i < m_dmaScanlineCount; ++i)
                {
                    for (uint32_t j = 0; j < m_dmaStride; ++j)
                    {
                        if (bus)
                        {
                            uint32_t word = bus->read32(dmaSrc);
                            bus->write32(dmaDst, word);
                        }
                        dmaDst += 4u;
                        dmaSrc += 4u;
                    }
                }

                // Signal DMA completion to the CPU.
                if (m_irqCallback)
                    m_irqCallback(0x12);
            }
            return;
        }

        case 1:
            m_dmaSrcAddr       = data;
            return;

        case 2:
            m_dmaStride        = data;
            return;

        case 3:
            m_dmaScanlineCount = data;
            return;

        case 4:
            m_dmaStartOffset   = data;
            return;

        default:
            return;
    }
}

// ===========================================================================
// AUX register 0x1A — palette write
// ===========================================================================

// ---------------------------------------------------------------------------
// auxPaletteWrite(data)
//
// The 32-bit word written by the CPU:
//   bits [14:12]  R (3-bit, MAME pal3bit)
//   bits [11:8]   G (4-bit, MAME pal4bit)
//   bits [7:4]    B (4-bit, MAME pal4bit)
//   bits [3:0]    reserved / ignored
//
// The MAME palette device stores 2048 entries (xRGB_444 + big-endian noted
// in the palette_device config).  We mirror that with our own m_palette[]
// array of expanded ARGB8888 values.
//
// Note: MAME masks the pointer with 0x7FF (= 2047) before indexing, giving
// a natural wrap-around at 2048.  We replicate that exactly.
// ---------------------------------------------------------------------------

void Ppu::auxPaletteWrite(uint32_t data)
{
    int idx = m_palettePointer & 0x7FF; // 11-bit = 0..2047

    m_1aData[idx] = data;

    uint8_t r = static_cast<uint8_t>((data >> 12) & 0x07u); // 3-bit
    uint8_t g = static_cast<uint8_t>((data >>  8) & 0x0Fu); // 4-bit
    uint8_t b = static_cast<uint8_t>((data >>  4) & 0x0Fu); // 4-bit

    m_palette[idx] = argb(expand3to8(r), expand4to8(g), expand4to8(b));

    ++m_palettePointer;
}

// ===========================================================================
// renderFrame()
//
// Translates m_vram → m_frame (ARGB8888) each emulated frame.
//
// Guard conditions (same as MAME screen_update_leapster):
//   • bit 31 of m_displayFormat must be set  (display enable)
//   • bits[30:0] must be 3 or 4              (known mode)
//
// If the guard fails the previous frame contents are preserved (not cleared),
// matching observed MAME behaviour where the screen is simply not updated.
//
// --- Mode 4 — RGB444 packed (the common game mode) -----------------------
//
//   Every 3 bytes in VRAM encode 2 horizontal pixels:
//
//     byte0  = RRRRGGGG          (pixel 0: R4 in [7:4], G4 in [3:0])
//     byte1  = BBBBRRRR          (pixel 0: B4 in [7:4]; pixel 1: R4 in [3:0])
//     byte2  = GGGGBBBB          (pixel 1: G4 in [7:4], B4 in [3:0])
//
//   Extracting pixel 0:
//     R4 = byte0 >> 4
//     G4 = byte0 & 0x0F
//     B4 = byte1 >> 4
//
//   Extracting pixel 1:
//     R4 = byte1 & 0x0F
//     G4 = byte2 >> 4
//     B4 = byte2 & 0x0F
//
//   MAME pal444(word, rShift, gShift, bShift) is equivalent to extracting
//   the nibble at each shift position and expanding to 8-bit.
//
//   For pixel 0 MAME calls:
//     pal444(bytes[0] | ((bytes[1] & 0xF0) << 4), 8, 4, 0)
//     → the 12-bit value is:  R4 at [11:8], G4 at [7:4], B4 at [3:0]
//     This packs as: (byte0 << 4) | (byte1 >> 4) for the upper 8 bits,
//                    byte0 & 0x0F for the mid nibble, byte1 >> 4 bottom.
//   We replicate the extraction directly without forming the intermediate
//   word, which is clearer and equally correct.
//
//   For pixel 1 MAME calls:
//     pal444((bytes[2] << 4) | (bytes[1] & 0x0F), 0, 8, 4)
//     → shifts the channels so R is in [3:0], G in [11:8], B in [7:4].
//   Again we extract directly.
//
//   Inner loop iterates j = 0..79 (80 triplets = 240 bytes = 160 pixels).
//
// --- Mode 3 — RGB332 (touch calibration, some menus) ---------------------
//
//   One byte per pixel:  RRRGGGBB
//     R3 = byte >> 5
//     G3 = (byte >> 2) & 0x07
//     B2 = byte & 0x03
//
//   MAME pal332(byte, rShift=5, gShift=2, bShift=0) — same extraction.
//   B is only 2 bits; expand with:  B8 = (B2 << 6) | (B2 << 4) | (B2 << 2) | B2
//   (MAME pal2bit pattern: replicate to fill 8 bits).
//
// ===========================================================================

const uint32_t* Ppu::renderFrame()
{
    // Extract mode field (bits[30:0]) and enable bit (bit 31).
    bool     enabled = (m_displayFormat & 0x80000000u) != 0u;
    uint32_t mode    =  m_displayFormat & 0x7FFFFFFFu;

    if (!enabled || (mode != 3u && mode != 4u))
    {
        // Display disabled or unknown mode — return previous frame unchanged.
        return m_frame.data();
    }

    if (mode == 4u)
    {
        // RGB444 packed: 80 triplets per scanline → 160 pixels per row.
        for (int row = 0; row < H; ++row)
        {
            uint32_t rowBase = m_framebufferBase
                             + static_cast<uint32_t>(row) * m_stride;

            for (int col = 0; col < 80; ++col)
            {
                uint32_t byteAddr = rowBase + static_cast<uint32_t>(col) * 3u;

                // Bounds-guard: if the encoded triplet overflows VRAM, fill
                // with opaque black rather than reading garbage.
                if (byteAddr + 2u >= VRAM_SIZE)
                {
                    m_frame[row * W + col * 2    ] = 0xFF000000u;
                    m_frame[row * W + col * 2 + 1] = 0xFF000000u;
                    continue;
                }

                uint8_t b0 = m_vram[byteAddr    ]; // RRRRGGGG  (pixel 0)
                uint8_t b1 = m_vram[byteAddr + 1]; // BBBBRRRR  (lo = pix 1 R)
                uint8_t b2 = m_vram[byteAddr + 2]; // GGGGBBBB  (pixel 1)

                // Pixel 0
                // uint8_t r0 = b0 >> 4;
                // uint8_t g0 = b0 & 0x0Fu;
                // uint8_t b_0 = b1 >> 4;
				uint8_t r0 = b1 >> 4;
				uint8_t g0 = b0 >> 4;
				uint8_t b_0 = b0 & 0x0Fu;
                m_frame[row * W + col * 2] =
                    argb(expand4to8(r0), expand4to8(g0), expand4to8(b_0));

                // Pixel 1
                uint8_t r1 = b1 & 0x0Fu;
                uint8_t g1 = b2 >> 4;
                uint8_t b1c = b2 & 0x0Fu;
                m_frame[row * W + col * 2 + 1] =
                    argb(expand4to8(r1), expand4to8(g1), expand4to8(b1c));
            }
        }
    }
    else // mode == 3
    {
        // RGB332: 1 byte per pixel, 160 bytes per scanline.
        for (int row = 0; row < H; ++row)
        {
            uint32_t rowBase = m_framebufferBase
                             + static_cast<uint32_t>(row) * m_stride;

            for (int col = 0; col < W; ++col)
            {
                uint32_t byteAddr = rowBase + static_cast<uint32_t>(col);

                if (byteAddr >= VRAM_SIZE)
                {
                    m_frame[row * W + col] = 0xFF000000u;
                    continue;
                }

                uint8_t byte = m_vram[byteAddr];

                // RRRGGGBB
                uint8_t r3 = byte >> 5;
                uint8_t g3 = (byte >> 2) & 0x07u;
                uint8_t b2 = byte & 0x03u;

                // Expand 3-bit channels with expand3to8.
                // Expand 2-bit blue: MAME pal2bit = (b2 << 6)|(b2 << 4)|(b2 << 2)|b2
                uint8_t b8 = static_cast<uint8_t>(
                    (b2 << 6) | (b2 << 4) | (b2 << 2) | b2);

                m_frame[row * W + col] =
                    argb(expand3to8(r3), expand3to8(g3), b8);
            }
        }
    }

    return m_frame.data();
}
