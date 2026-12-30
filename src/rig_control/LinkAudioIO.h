//=========================================================================
// Name:            LinkAudioIO.h
// Purpose:         The audio facet a networked rig controller (K4 Remote, or
//                  TCI) presents to LinkAudioDevice: a mono sample source/sink
//                  at the link's native rate. LinkAudioDevice clocks it and
//                  presents it to FreeDV as the "radio" sound card.
// License:         LGPL-2.1-or-later.
//=========================================================================
#ifndef LINK_AUDIO_IO_H
#define LINK_AUDIO_IO_H

#include <cstddef>
#include <cstdint>

class LinkAudioIO
{
public:
    virtual ~LinkAudioIO() = default;

    // Native mono sample rate of the link audio (e.g. 12000 for the K4).
    virtual int linkSampleRate() const = 0;

    // Fill up to maxSamples of mono RX audio; return how many were available.
    // Non-blocking.
    virtual size_t readRx(int16_t* mono, size_t maxSamples) = 0;

    // Hand n mono TX samples to the link (buffered and framed by the rig).
    // Only meaningful while transmitting; a no-op otherwise. Non-blocking.
    virtual void writeTx(const int16_t* mono, size_t n) = 0;

    // How long audio given to writeTx() takes to reach the radio. FreeDV waits
    // this long before it unkeys, so that the end of an over isn't cut off.
    virtual int64_t txLatencyMicroseconds() { return 0; }
};

#endif // LINK_AUDIO_IO_H
