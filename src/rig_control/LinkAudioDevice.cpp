//=========================================================================
// Name:            LinkAudioDevice.cpp
// License:         LGPL-2.1-or-later
//=========================================================================
#include "LinkAudioDevice.h"

#include <algorithm>
#include <chrono>

LinkAudioDevice::LinkAudioDevice(std::shared_ptr<LinkAudioIO> io, Direction direction,
                                 int numChannels, int framesPerPeriod)
    : io_(std::move(io)), direction_(direction),
      sampleRate_(io_ ? io_->linkSampleRate() : 12000),
      numChannels_(numChannels < 1 ? 1 : numChannels),
      framesPerPeriod_(framesPerPeriod < 1 ? sampleRate_ / 100 : framesPerPeriod)
{
    setDescription(direction_ == Input ? "Radio link (RX)" : "Radio link (TX)");
}

LinkAudioDevice::~LinkAudioDevice()
{
    stop();
}

void LinkAudioDevice::start()
{
    if (running_.exchange(true)) return;
    clockThread_ = std::thread(&LinkAudioDevice::clockLoop_, this);
}

void LinkAudioDevice::stop()
{
    if (!running_.exchange(false)) return;
    if (clockThread_.joinable()) clockThread_.join();
}

int64_t LinkAudioDevice::getLatencyInMicroseconds()
{
    int64_t period = (int64_t)framesPerPeriod_ * 1000000 / (sampleRate_ > 0 ? sampleRate_ : 12000);
    return period + (direction_ == Output && io_ ? io_->txLatencyMicroseconds() : 0);
}

void LinkAudioDevice::clockLoop_()
{
    using namespace std::chrono;

    const size_t frames = (size_t)framesPerPeriod_;
    const int ch = numChannels_;

    std::vector<int16_t> interleaved(frames * ch, 0);
    std::vector<int16_t> mono(frames, 0);

    const auto period = nanoseconds((int64_t)frames * 1000000000LL / sampleRate_);
    auto next = steady_clock::now();
    auto lastRx = next;

    while (running_.load())
    {
        next += period;

        if (direction_ == Input)
        {
            // Radio -> modem: pass on whatever has arrived. The radio's own
            // clock sets the pace: padding a late packet with silence would
            // cut holes in the modem signal. Silence is only made up when the
            // link has stopped sending altogether.
            for (int block = 0; block < 100 && running_.load(); ++block)
            {
                size_t got = io_ ? io_->readRx(mono.data(), frames) : 0;
                if (got > 0)
                {
                    lastRx = steady_clock::now();
                }
                else if (block == 0 && steady_clock::now() - lastRx > milliseconds(300))
                {
                    std::fill(mono.begin(), mono.end(), (int16_t)0);
                    got = frames;
                }
                if (got == 0) break;

                for (size_t f = 0; f < got; ++f)
                    for (int c = 0; c < ch; ++c)
                        interleaved[f * ch + c] = mono[f];
                if (onAudioDataFunction)
                    onAudioDataFunction(*this, interleaved.data(), got, onAudioDataState);
                if (got < frames) break;
            }
        }
        else
        {
            // Modem -> radio: FreeDV fills the (zeroed) buffer, we downmix and send.
            std::fill(interleaved.begin(), interleaved.end(), (int16_t)0);
            if (onAudioDataFunction)
                onAudioDataFunction(*this, interleaved.data(), frames, onAudioDataState);

            for (size_t f = 0; f < frames; ++f)
                mono[f] = interleaved[f * ch];     // channel 0 (TX is mono-duplicated)

            if (io_) io_->writeTx(mono.data(), frames);
        }

        auto now = steady_clock::now();
        if (next < now) next = now;                // never spiral if a callback ran long
        std::this_thread::sleep_until(next);
    }
}
