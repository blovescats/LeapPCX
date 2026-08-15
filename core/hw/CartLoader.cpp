#include "CartLoader.h"

#include <QFile>
#include <QFileInfo>

// ---------------------------------------------------------------------------
// CartLoader::load()
//
// Reads the file at path into dataOut verbatim.  No CRC lookup, no database
// check — any readable non-empty file is accepted as a cartridge ROM.
//
// The Leapster cartridge ROM window on the system bus is:
//   0x80000000 – 0x80FFFFFF  (16 MB, read-only)
//
// Cartridge ROMs observed in the wild are typically 4–32 MB, but the bus
// mapping caps the visible window at 16 MB.  Oversized images are loaded in
// full so that if the mapping is later extended the extra data is available
// without reloading.  Undersized images are fine — unmapped addresses above
// the ROM size return 0xFF (open-bus) from Bus::read8.
// ---------------------------------------------------------------------------
bool CartLoader::load(const QString        &path,
                      std::vector<uint8_t> &dataOut,
                      CartInfo             &infoOut)
{
    // Sanity cap well above any real cartridge (largest known Leapster carts
    // are tens of MB). Guards the 32-bit build against an oversized
    // allocation/read (e.g. the user picks an unrelated multi-GB file via
    // the "All Files" filter) that could otherwise throw/crash instead of
    // failing gracefully.
    static const qint64 kMaxCartFileSize = 256 * 1024 * 1024; // 256 MB

    QFileInfo fi(path);
    if (fi.size() <= 0 || fi.size() > kMaxCartFileSize)
        return false;

    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;

    QByteArray raw = f.readAll();
    if (raw.isEmpty())
        return false;

    dataOut.assign(raw.constData(), raw.constData() + raw.size());

    infoOut.path   = QFileInfo(path).absoluteFilePath();
    infoOut.size   = static_cast<uint32_t>(dataOut.size());
    infoOut.loaded = true;

    return true;
}
