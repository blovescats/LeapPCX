#ifndef ROMLOADER_H
#define ROMLOADER_H

#include <cstdint>
#include <vector>
#include <QString>

// ---------------------------------------------------------------------------
// RomInfo — populated by RomLoader::load(), consumed by EmulatorCore to size
// RAM and EEPROM before construction.
// ---------------------------------------------------------------------------
struct RomInfo {
    QString  title;
    uint32_t crc32;
    uint32_t biosRomSize;       // bytes
    uint32_t ramSize;       // bytes (e.g. 2 * 1024 * 1024)
    uint32_t sysEepromSize;    // bytes (e.g. 256)
	uint32_t cpuSpeed;     // 96 MHz for every model (matches MAME: ARCA5(config, m_maincpu, 96000000) is unconditional in leapster.cpp)
	uint8_t  consoleType;  // 0 = LS2003, 1 = LS2005, 2 = L-MAX, 3 = LSTV, 4 = LPSR2
    bool     identified;    // false → unknown ROM, defaults used
};

// ---------------------------------------------------------------------------
// RomLoader — stateless utility, all methods static.
// No Qt dependency except QString for the path.
// ---------------------------------------------------------------------------
class RomLoader
{
public:
    // Read file from disk, compute CRC32, look up in internal DB.
    // Returns true on success; dataOut holds the raw bytes, infoOut is filled.
    // Returns false if the file cannot be opened or is empty.
    static bool load(const QString &path,
                     std::vector<uint8_t> &dataOut,
                     RomInfo              &infoOut);

    // Standalone CRC32 (ISO 3309 / Ethernet polynomial 0xEDB88320).
    static uint32_t crc32(const uint8_t *data, uint32_t size);
	static const char* consoleTypeName(uint8_t type);

private:
    RomLoader() {} // not instantiable

    // Identify a ROM by CRC + size against the internal database.
    // Returns default RomInfo with identified=false if no match.
    static RomInfo identify(uint32_t crc, uint32_t size);
};

#endif // ROMLOADER_H
