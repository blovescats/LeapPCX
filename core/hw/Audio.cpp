#include "Audio.h"

Audio::Audio() {}

void Audio::reset()
{
    // TODO: clear sample buffers, reset channel registers
}

void Audio::step(int cycles)
{
    // TODO: advance the audio state machine by `cycles` CPU cycles.
    // When implemented, this is where you'd generate PCM samples and
    // push them to a Qt audio output buffer.
    (void)cycles;
}

uint8_t Audio::readReg(uint32_t offset) const
{
    // TODO: return the audio register at this offset
    (void)offset;
    return 0x00;
}

void Audio::writeReg(uint32_t offset, uint8_t val)
{
    // TODO: handle writes to audio control registers
    (void)offset;
    (void)val;
}
