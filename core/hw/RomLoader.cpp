#include "RomLoader.h"

#include <QFile>

// ---------------------------------------------------------------------------
// CRC32
// ---------------------------------------------------------------------------

uint32_t RomLoader::crc32(const uint8_t *data, uint32_t size)
{
    // Build lookup table on first call.
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = true;
    }

    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < size; ++i)
        crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

// ---------------------------------------------------------------------------
// ROM database
// ---------------------------------------------------------------------------

RomInfo RomLoader::identify(uint32_t crc, uint32_t size)
{
    struct Entry {
        uint32_t    crc;
        uint32_t    size;
        const char *title;       // description of BIOS ROM
		uint8_t     consoleType; // console type 0 = OG Leapster (2003)
								 // console type 1 = Leapster 2005 (Grasshopper)
								 // console type 2 = Leapster L-MAX (2005)
								 // console type 3 = Leapster TV (Roadrunner, 2006)
								 // console type 4 = Leapster 2 (2008)
    };

    static const Entry db[] = {
     // { crc, size, title, consoleType },
		{ 0xAF05E5A0u, 0x200000u, "OG Leapster BaseROM - Universal v1.5 (Sep 04 2003)", 0},
		// { 0xAF05E5A0u, 0x200000u, "OG Leapster BaseROM - Universal v1.5 (Sep 04 2003)", 4}, // force 16 MB L2 hardware config
		{ 0x9639B3AEu, 0x800000u, "OG Leapster BaseROM - US v2.1 (Apr 13 2005)", 1},
		{ 0xB466E14Du, 0x800000u, "OG Leapster BaseROM - UK v2.1 (Aug 30 2005)", 1},
		{ 0xA69ED8CAu, 0x800000u, "OG Leapster BaseROM - German v2.1 (Oct 21 2005) (bad dump?)", 1},
		{ 0xB43345E7u, 0x800000u, "OG Leapster BaseROM - Spanish v1.0 (Apr 03 2006)", 1},
	 // Leapster TV BIOSes
		{ 0x194CC724u, 0x200000u, "Leapster TV BaseROM - Universal v2.1.11 (Apr 13 2006)", 3},
	 // Leapster L-MAX BIOSes
		{ 0x80BB4E58u, 0x800000u, "Leapster L-MAX BaseROM - US v2.1 (Mar 04 2005)", 2},
		{ 0xE1140475u, 0x800000u, "Leapster L-MAX BaseROM - Universal? v2.2 (Jan 12 2006)", 2},
	 // Leapster 2 BIOSes
		{ 0x4D223022u, 0x800000u, "Leapster 2 BaseROM - Connected B5 (Feb 29 2008)", 4},
		{ 0xFA94D9A7u, 0x800000u, "Leapster 2 BaseROM - v0.6 (Feb 02 2009)", 4},
		{ 0x57BDE604u, 0x800000u, "Leapster 2 BaseROM - CIP3 M9 (Mar 29 2011)", 4}
    };
    static const uint32_t dbSize = sizeof(db) / sizeof(db[0]);

    for (uint32_t i = 0; i < dbSize; ++i) {
        if (db[i].crc == crc && db[i].size == size) {
            RomInfo info;
            info.title      = QString::fromUtf8(db[i].title);
            info.crc32      = crc;
            info.biosRomSize    = size;
			info.consoleType = db[i].consoleType;
			info.identified = true;
			if (info.consoleType == 4) {     // higher specs for Leapster 2
				info.ramSize    = 16777216;  // 16 MB
				info.sysEepromSize = 131072;    // 128 KB
				// MAME's leapster.cpp instantiates ARCA5(config, m_maincpu, 96000000)
				// unconditionally for every ROM_START (leapster/leapstertv/leapsterlmx/
				// leapster2) -- there is no higher-clock config for the Leapster 2
				// (even though the Leapster2 is often cited as having an "overclocked"
				// CPU, the L2 was already proven as 96 MHz by toadster172 testing.
				// Either the L2 doesn't have an overclocked CPU, it isn't set to use
				// the overclocking at boot, or the OG Leapster isn't actually 96 MHz.
				// The timer tick math (Bus.cpp: elapsed_cpu * 16'000'000 / cpuHz) and
				// CYCLES_PER_FRAME both depend on this being right, so keep it at
				// 96 MHz for every model to match MAME exactly.
				info.cpuSpeed   = 96000000; // 96 MHz (matches MAME for all variants)
			} else {
				info.ramSize = 2097152;      // 2 MB
				info.sysEepromSize = 256;       // 256 B
				info.cpuSpeed = 96000000;    // 96 MHz
			}
            return info;
        }
    }

    // Unknown ROM — safe defaults so the emulator can still attempt to run it.
    RomInfo info;
    info.title      = QString("Unknown (CRC32 %1)").arg(crc, 8, 16, QChar('0'));
    info.crc32      = crc;
    info.biosRomSize    = size;
    info.ramSize    = 2097152; // 2 MB
    info.sysEepromSize = 256;     // 256 B
	info.cpuSpeed = 96000000;  // 96 MHz
    info.identified = false;
    return info;
}

// ---------------------------------------------------------------------------
// load()
// ---------------------------------------------------------------------------

bool RomLoader::load(const QString &path,
                     std::vector<uint8_t> &dataOut,
                     RomInfo              &infoOut)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;

    QByteArray raw = f.readAll();
    if (raw.isEmpty())
        return false;

    dataOut.assign(raw.constData(), raw.constData() + raw.size());

    uint32_t crc  = crc32(dataOut.data(), static_cast<uint32_t>(dataOut.size()));
    infoOut       = identify(crc, static_cast<uint32_t>(dataOut.size()));
    return true;
}

const char* RomLoader::consoleTypeName(uint8_t type) {
	switch (type) {
		case 0: return "OG 2003 Leapster";
		case 1: return "2005 Leapster (Grasshopper)";
		case 2: return "Leapster L-MAX (2005)";
		case 3: return "Leapster TV (Roadrunner, 2006)";
		case 4: return "Leapster 2 (2008)";
		default: return "Unknown Console";
	}
}
