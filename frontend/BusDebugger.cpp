#include "BusDebugger.h"
#include "../core/hw/Bus.h"

BusDebugger::BusDebugger(EmulatorCore *core, QObject *parent)
    : QObject(parent)
    , m_core(core)
{}

// ---------------------------------------------------------------------------
// safeToRead
// ---------------------------------------------------------------------------
bool BusDebugger::safeToRead(uint32_t addr) const
{
    const std::vector<MemoryRegion> &map = m_core->memoryMap();
    for (size_t i = 0; i < map.size(); ++i) {
        const MemoryRegion &r = map[i];
        if (r.base == 0xFFFFFFFFu) break;
        if (!r.contains(addr))     continue;
        return r.read_ptr != 0;
    }
    return false;
}

// ---------------------------------------------------------------------------
// isMmioRead — true if addr is covered by an MMIO region (handler-dispatched
// read, no direct pointer).  We allow the hex viewer to call Bus::read8 for
// these because all current Leapster MMIO stubs return a fixed/shadow value
// and do not advance FIFOs or clear interrupt flags on read.
// ---------------------------------------------------------------------------
bool BusDebugger::isMmioRead(uint32_t addr) const
{
    const std::vector<MemoryRegion> &map = m_core->memoryMap();
    for (size_t i = 0; i < map.size(); ++i) {
        const MemoryRegion &r = map[i];
        if (r.base == 0xFFFFFFFFu) break;
        if (!r.contains(addr))     continue;
        // Mapped, but no direct pointer → MMIO callback region.
        return (r.read_ptr == 0) && (r.read_handler != 0);
    }
    return false;
}

// ---------------------------------------------------------------------------
// regionName
// ---------------------------------------------------------------------------
QString BusDebugger::regionName(uint32_t addr) const
{
    // Named ranges — checked before the generic map scan so we can give
    // meaningful names to sub-regions of larger mapped blocks.
    struct NamedRange {
        uint32_t    base;
        uint32_t    size;
        const char *name;
    };
    // Fine-grained MMIO entries must come before the catch-all 0x01800000
    // entry so the more specific name wins (linear first-match search).
    static const NamedRange namedRanges[] = {
        // BIOS / ROM
        { 0x00000000u, 0x00400000u, "BIOS ROM"              },
        // MMIO sub-regions (0x0180_0000 – 0x0180_FFFF)
        { 0x01800030u, 0x00000010u, "MMIO: EEPROM ctrl"     },
        { 0x01800080u, 0x00000004u, "MMIO: IRQ flags"       },
        { 0x01800090u, 0x0000001Cu, "MMIO: ADC ctrl"        },
        { 0x01801000u, 0x0000001Cu, "MMIO: Unknown (zero)"  },
        { 0x01802070u, 0x00000010u, "MMIO: Audio voice cmd" },
        { 0x01804000u, 0x00001000u, "MMIO: Audio channels"  },
        { 0x01808084u, 0x0000001Cu, "MMIO: LCD controller"  },
        { 0x01808800u, 0x0000001Cu, "MMIO: DMA engine"      },
        { 0x01809004u, 0x00000004u, "MMIO: HW config"       },
        { 0x01809008u, 0x00000004u, "MMIO: CPU clk div"     },
        { 0x0180B000u, 0x0000000Cu, "MMIO: B-range regs"    },
        { 0x0180D000u, 0x00000900u, "MMIO: Timers / UART"   },
        // Catch-all for unmapped bytes within the MMIO page
        { 0x01800000u, 0x00010000u, "MMIO page (unmapped)"  },
        // VRAM
        { 0x03000000u, 0x00010000u, "VRAM"                  },
        { 0x03010000u, 0x00020000u, "VRAM Overflow"         },
        // RAM
        { 0x3C000000u, 0x00200000u, "Main RAM"              },
        { 0x3C200000u, 0x00E00000u, "Extended RAM"          },
        // ROM mirror
        { 0x40000000u, 0x00400000u, "BIOS ROM (mirror)"     },
        // Cart
        { 0x80000000u, 0x01000000u, "Cart ROM"              },
        { 0xFFFFFFFFu, 0,            0                      }  // sentinel
    };

    for (int i = 0; namedRanges[i].name != 0; ++i) {
        const NamedRange &nr = namedRanges[i];
        if (addr >= nr.base && addr < (nr.base + nr.size))
            return QString::fromLatin1(nr.name);
    }
    return QString("Unmapped");
}

// ---------------------------------------------------------------------------
// read8
// ---------------------------------------------------------------------------
uint8_t BusDebugger::read8(uint32_t addr) const
{
    // Direct-mapped RAM/ROM — safe, no side-effects.
    if (safeToRead(addr))
        return m_core->bus()->read8(addr);

    // MMIO region with a read handler — call through the bus dispatch path.
    // All current Leapster MMIO handlers return shadow/fixed values and do
    // not clear interrupt flags or advance FIFOs on read, so this is safe
    // to call from the paused-state debugger.
    if (isMmioRead(addr))
        return m_core->bus()->read8(addr);

    // Unmapped — return open-bus 0xFF.
    return 0xFF;
}

// ---------------------------------------------------------------------------
// write8
// ---------------------------------------------------------------------------
void BusDebugger::write8(uint32_t addr, uint8_t val)
{
    m_core->bus()->write8(addr, val);
}

// ---------------------------------------------------------------------------
// readBlock
// ---------------------------------------------------------------------------
QByteArray BusDebugger::readBlock(uint32_t base, uint32_t len) const
{
    QByteArray out;
    out.resize(static_cast<int>(len));
    for (uint32_t i = 0; i < len; ++i) {
        // Guard against 32-bit wrap-around
        uint32_t addr = base + i;
        if (addr < base && i > 0)
            break;
        out[static_cast<int>(i)] = static_cast<char>(read8(addr));
    }
    return out;
}

// ---------------------------------------------------------------------------
// isPaused
// ---------------------------------------------------------------------------
bool BusDebugger::isPaused() const
{
    return m_core->isPaused();
}
