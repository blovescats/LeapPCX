#ifndef BUSDEBUGGER_H
#define BUSDEBUGGER_H

#include <QObject>
#include <QString>
#include <QByteArray>
#include <cstdint>

#include "../core/EmulatorCore.h"

// ---------------------------------------------------------------------------
// BusDebugger
//
// Qt-aware adapter that sits between the raw Bus and the HexViewerWidget.
// All reads/writes go through here so the widget never touches EmulatorCore
// or Bus directly.
//
// CONTRACT: every method that calls bus()->read8 / write8 must only be
// invoked while the emulator is paused (isPaused() == true).  The hex viewer
// enforces this — it disables edits and live reads when not paused.
// ---------------------------------------------------------------------------
class BusDebugger : public QObject
{
    Q_OBJECT

public:
    explicit BusDebugger(EmulatorCore *core, QObject *parent = 0);

    // -----------------------------------------------------------------------
    // Address classification
    //
    // safeToRead  — true if addr is backed by a direct pointer (plain RAM /
    //               ROM).  Reads have no hardware side-effects.
    //
    // isMmioRead  — true if addr is covered by an MMIO region (read_ptr is
    //               null but a read_handler exists).  These are readable via
    //               the bus dispatch path; most Leapster MMIO stubs return a
    //               fixed value and are safe to call from the debugger.
    //
    // If neither is true the address is unmapped and read8 returns 0xFF.
    // -----------------------------------------------------------------------
    bool safeToRead (uint32_t addr) const;
    bool isMmioRead (uint32_t addr) const;

    // Human-readable name for the region that contains addr.
    // Returns "Unmapped" for addresses not covered by any region.
    QString regionName(uint32_t addr) const;

    // -----------------------------------------------------------------------
    // Single-byte read/write — emulator MUST be paused.
    // read8 returns 0xFF for unmapped addresses.
    // For safeToRead addresses it indexes the backing buffer directly.
    // For isMmioRead addresses it calls Bus::read8 via the MMIO handler.
    // write8 forwards to Bus::write8; ROM/unmapped writes are silently
    // discarded by the bus (this is correct and expected behaviour).
    // -----------------------------------------------------------------------
    uint8_t  read8 (uint32_t addr) const;
    void     write8(uint32_t addr, uint8_t val);

    // -----------------------------------------------------------------------
    // Block read — reads 'len' bytes starting at 'base' into a QByteArray.
    // Bytes at unsafe addresses are returned as 0xFF.
    // Wraps correctly at the 32-bit boundary (stops before 0x100000000).
    // -----------------------------------------------------------------------
    QByteArray readBlock(uint32_t base, uint32_t len) const;

    // Convenience: is the emulator currently paused?
    bool isPaused() const;

private:
    EmulatorCore *m_core;
};

#endif // BUSDEBUGGER_H
