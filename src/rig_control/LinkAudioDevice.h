//=========================================================================
// Name:            LinkAudioDevice.h
// Purpose:         A FreeDV IAudioDevice backed by a networked rig link
//                  (K4 Remote or TCI) instead of a local sound card. It
//                  presents the radio side of FreeDV's audio to the link:
//                  an INPUT device clocks decoded RX audio into the modem,
//                  an OUTPUT device clocks modem TX audio out to the link.
//
//                  The link is mono at its native rate (LinkAudioIO::
//                  linkSampleRate(), e.g. 12 kHz for the K4); FreeDV's own
//                  pipeline resamples that to the modem rate, so no resampler
//                  is needed here. A software clock (steady_clock) paces the
//                  callback since there is no hardware clock.
// License:         LGPL-2.1-or-later.
//=========================================================================
#ifndef LINK_AUDIO_DEVICE_H
#define LINK_AUDIO_DEVICE_H

#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#include <cstdint>

#include "../audio/IAudioDevice.h"
#include "LinkAudioIO.h"

class LinkAudioDevice : public IAudioDevice
{
public:
    enum Direction { Input, Output };

    // numChannels: what FreeDV asked for (it opens the radio device with 2).
    // framesPerPeriod: samples per callback at the link rate (software clock
    //   granularity); 0 is 10 ms' worth.
    LinkAudioDevice(std::shared_ptr<LinkAudioIO> io, Direction direction,
                    int numChannels, int framesPerPeriod = 0);
    virtual ~LinkAudioDevice();

    virtual int getNumChannels() FREEDV_NONBLOCKING override { return numChannels_; }
    virtual int getSampleRate() const FREEDV_NONBLOCKING override { return sampleRate_; }

    virtual void start() override;
    virtual void stop() override;
    virtual bool isRunning() override { return running_.load(); }

    virtual int64_t getLatencyInMicroseconds() override;

private:
    void clockLoop_();

    std::shared_ptr<LinkAudioIO> io_;
    Direction direction_;
    int sampleRate_;
    int numChannels_;
    int framesPerPeriod_;

    std::atomic<bool> running_{false};
    std::thread clockThread_;
};

#endif // LINK_AUDIO_DEVICE_H
