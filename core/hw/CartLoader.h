#ifndef CARTLOADER_H
#define CARTLOADER_H

#include <cstdint>
#include <vector>
#include <QString>

// ---------------------------------------------------------------------------
// CartInfo — populated by CartLoader::load(), consumed by EmulatorCore to
// map the cartridge ROM onto the bus.
//
// Unlike BIOS ROMs, cartridges are not CRC-identified against a database.
// CartInfo is intentionally minimal; fields can be extended later if cart
// metadata (save type, mapper flags, etc.) is needed.
// ---------------------------------------------------------------------------
struct CartInfo
{
    QString  path;          // absolute path to the loaded file
    uint32_t size;          // byte length of the ROM data
    bool     loaded;        // false if no cart has been loaded yet
};

// ---------------------------------------------------------------------------
// CartLoader — stateless utility, all methods static.
//
// Mirrors the RomLoader interface so the two stay consistent.  No CRC lookup
// is performed; any file that can be opened and read is accepted.
// ---------------------------------------------------------------------------
class CartLoader
{
public:
    // Read the cartridge ROM from disk into dataOut and fill infoOut.
    // Returns true on success; false if the file cannot be opened or is empty.
    static bool load(const QString        &path,
                     std::vector<uint8_t> &dataOut,
                     CartInfo             &infoOut);

private:
    CartLoader() {} // not instantiable
};

#endif // CARTLOADER_H
