#include "Ram.h"

#include <algorithm>
#include <cstring>

Ram::Ram(uint32_t size) : m_data(size, 0) {}

void Ram::reset()
{
    std::fill(m_data.begin(), m_data.end(), 0);
}

// ---------------------------------------------------------------------------
// Reads
// ---------------------------------------------------------------------------

uint8_t Ram::read8(uint32_t addr) const
{
    // TODO: bounds check / mirror handling
    return m_data[addr - BASE];
}

uint16_t Ram::read16(uint32_t addr) const
{
    uint32_t o = addr - BASE;
    return static_cast<uint16_t>(m_data[o])
         | (static_cast<uint16_t>(m_data[o + 1]) << 8);
}

uint32_t Ram::read32(uint32_t addr) const
{
    uint32_t o = addr - BASE;
    return  static_cast<uint32_t>(m_data[o])
         | (static_cast<uint32_t>(m_data[o + 1]) << 8)
         | (static_cast<uint32_t>(m_data[o + 2]) << 16)
         | (static_cast<uint32_t>(m_data[o + 3]) << 24);
}

// ---------------------------------------------------------------------------
// Writes
// ---------------------------------------------------------------------------

void Ram::write8(uint32_t addr, uint8_t val)
{
    m_data[addr - BASE] = val;
}

void Ram::write16(uint32_t addr, uint16_t val)
{
    uint32_t o = addr - BASE;
    m_data[o]     = static_cast<uint8_t>(val);
    m_data[o + 1] = static_cast<uint8_t>(val >> 8);
}

void Ram::write32(uint32_t addr, uint32_t val)
{
    uint32_t o = addr - BASE;
    m_data[o]     = static_cast<uint8_t>(val);
    m_data[o + 1] = static_cast<uint8_t>(val >> 8);
    m_data[o + 2] = static_cast<uint8_t>(val >> 16);
    m_data[o + 3] = static_cast<uint8_t>(val >> 24);
}

// ---------------------------------------------------------------------------
// Misc
// ---------------------------------------------------------------------------

uint32_t Ram::size() const
{
    return static_cast<uint32_t>(m_data.size());
}

const std::vector<uint8_t>& Ram::blob() const
{
    return m_data;
}
