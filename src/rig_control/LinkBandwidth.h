//=========================================================================
// Name:            LinkBandwidth.h
// Purpose:         Sets a network radio's receive bandwidth while FreeDV uses
//                  it, and puts the operator's own back afterwards.
// License:         GPL-3.0-or-later
//=========================================================================
#ifndef LINK_BANDWIDTH_H
#define LINK_BANDWIDTH_H

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

// A band is the lowest and highest audio frequency received, in Hz (the lowest
// can be below 0: 4 kHz about 1500 Hz). It's changed once, so what the operator
// does at the radio afterwards stays, and only if the radio has said what it was.
class LinkBandwidth
{
public:
    enum Kind { OTHER, VOICE, DATA };        // radios keep a bandwidth for each
    static constexpr int CENTER = 1500;      // RADE's, about

    std::function<void()> ask;               // for report() to be called
    std::function<void(int low, int high)> set;

    // 0 leaves it alone.
    void want(int hz) { wanted_ = hz; }

    void connected(int64_t now)
    {
        std::lock_guard<std::mutex> lk(mutex_);
        since_ = asked_ = now;
        known_ = false;
    }

    void report(int low, int high)
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (high <= low) return;
        low_ = low; high_ = high; known_ = true;
    }

    // Now and then, while connected. A second and more is left for FreeDV's
    // frequency and mode to reach the radio, whose bandwidth that can change.
    void tick(int64_t now, Kind kind, bool transmitting)
    {
        if (wanted_ == 0) return;
        bool asking = false, setting = false;
        int low = 0, high = 0;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            if (applied_ || finished_) return;
            if (transmitting || kind == OTHER || kind != kind_)
            {
                kind_ = kind;
                since_ = asked_ = now;
                known_ = false;
                return;
            }
            if (now - since_ >= 2500 && known_)
            {
                applied_ = setting = true;
                oldLow_ = low_; oldHigh_ = high_;
                low = CENTER - wanted_ / 2; high = low + wanted_;
            }
            else if (now - since_ >= 1000 && now - since_ < 10000 && now - asked_ >= 500)
            {
                asked_ = now;
                asking = true;
            }
        }
        if (setting) set(low, high);
        else if (asking) ask();
    }

    // Before disconnecting. Waits a moment for the radio to say it's so.
    void restore(Kind kind)
    {
        int low, high;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            finished_ = true;
            // In another kind of mode, the bandwidth is that mode's own.
            if (!applied_ || kind != kind_) return;
            applied_ = known_ = false;
            low = oldLow_; high = oldHigh_;
        }
        set(low, high);
        for (int i = 0; i < 25; ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            std::lock_guard<std::mutex> lk(mutex_);
            if (known_) return;
        }
    }

    void begin()
    {
        std::lock_guard<std::mutex> lk(mutex_);
        applied_ = finished_ = known_ = false;
        kind_ = OTHER;
    }

private:
    std::mutex mutex_;
    int wanted_{0};
    Kind kind_{OTHER};
    int64_t since_{0}, asked_{0};
    bool known_{false}, applied_{false}, finished_{false};
    int low_{0}, high_{0}, oldLow_{0}, oldHigh_{0};
};

#endif // LINK_BANDWIDTH_H
