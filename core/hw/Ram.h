#ifndef RAM_H
#define RAM_H

#include <cstdint>
#include <vector>

// ---------------------------------------------------------------------------
// Ram — flat byte array representing the Leapster's main RAM.
//
// Base address and size are hardware constants; size is confirmed by RomInfo
// before this class is constructed so EmulatorCore can pass the right value.
//
// Address range: 0x3C000000 – 0x3C1FFFFF (2 MB default)
// ---------------------------------------------------------------------------
class Ram
{
public:
    static const uint32_t BASE = 0x3C000000u;

    explicit Ram(uint32_t size);

    void reset();                   // zero all bytes

    uint8_t  read8 (uint32_t addr) const;
    uint16_t read16(uint32_t addr) const; // little-endian
    uint32_t read32(uint32_t addr) const; // little-endian
    void     write8 (uint32_t addr, uint8_t  val);
    void     write16(uint32_t addr, uint16_t val);
    void     write32(uint32_t addr, uint32_t val);

    uint32_t               size() const;
    const std::vector<uint8_t>& blob() const; // raw bytes for save state

private:
    std::vector<uint8_t> m_data;
};

#endif // RAM_H
