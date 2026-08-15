#ifndef AUDIO_H
#define AUDIO_H

#include <cstdint>

// ---------------------------------------------------------------------------
// Audio — stub matching MAME's MACHINE_NO_SOUND for the Leapster.
//
// The real hardware has an audio subsystem but it is undocumented and the
// MAME fork does not implement it.  All methods are intentional no-ops so
// the hook points exist in the right places when implementation begins.
// ---------------------------------------------------------------------------
class Audio
{
public:
    Audio();

    // Power-on / soft reset.
    void reset();

    // Called by EmulatorCore once per frame with the number of CPU cycles
    // that elapsed.  Use this to drive a sample-accurate audio callback later.
    void step(int cycles);

    // ---------------------------------------------------------------------------
    // Bus interface stubs — wired up when the audio I/O register map is known.
    // ---------------------------------------------------------------------------
    uint8_t readReg (uint32_t offset) const;
    void    writeReg(uint32_t offset, uint8_t val);
};


#endif // AUDIO_H
