//=========================================================================
// Name:            K4TxGuard.h
// Purpose:         K4 Remote transmit protection: calibrate drive to ALC ~5,
//                  reduce on high ALC, and trip (unkey) on emergency ALC, lost
//                  meters, audio stall, or headroom fault. std C++ port of
//                  WSJT-Z's K4RemoteTxGuard (from K4-WSJTX, GPL-3.0-or-later).
//=========================================================================
#ifndef K4_TX_GUARD_H
#define K4_TX_GUARD_H

#include <atomic>
#include <memory>
#include <string>
#include <vector>
#include <cstdint>

struct K4TxControl
{
    std::atomic<uint64_t> generation{0};
    std::atomic<float> gain{0.5f};
    std::atomic<uint64_t> audio_fault{0};
    std::atomic<bool> calibrating{false};
    bool allows(uint64_t id) const
    { return id && generation.load(std::memory_order_acquire) == id; }
    void close(uint64_t id)
    { generation.compare_exchange_strong(id, 0, std::memory_order_acq_rel); }
};

class K4TxGuard
{
public:
    enum class Action { None, Reduced, Tripped, Calibrated };

    static constexpr float minimum_gain = 1.f / 32768.f;
    static constexpr float calibration_start_gain = 1.f / 32.f;
    static constexpr float maximum_gain = 0.5f;
    static constexpr int reduce_alc = 6;
    static constexpr int target_alc = 5;
    static constexpr int stop_alc = 10;
    static constexpr int meter_timeout_ms = 1500;           // while calibrating
    // Longer than WSJT-Z's 1500 ms: an over of speech can last minutes, on a
    // level that was right until then, and a network can pause for a few seconds.
    static constexpr int over_meter_timeout_ms = 5000;

    explicit K4TxGuard(std::shared_ptr<K4TxControl> control) : control_(std::move(control)) {}

    bool begin(uint64_t generation, int64_t now, bool calibration = false);
    void stop();
    void acknowledge();
    void audio_accepted(int64_t now);
    Action meter(const std::string& command, int64_t now);
    Action tick(int64_t now);
    Action trip(const std::string& reason);

    // How long ago the last ALC reading came, or the over began.
    int64_t meter_age(int64_t now) const { return now - last_meter_; }
    bool active() const { return active_; }
    bool latched() const { return latched_; }
    bool calibrating() const { return calibrating_; }
    const std::string& reason() const { return reason_; }

private:
    std::shared_ptr<K4TxControl> control_;
    uint64_t generation_{0};
    bool active_{false};
    bool latched_{false};
    bool calibrating_{false};
    bool below_target_seen_{false};
    int64_t started_{0};
    int64_t stable_since_{-1};
    int64_t adjusted_{0};
    int64_t first_audio_{-1};
    int64_t last_audio_{-1};
    int64_t last_meter_{0};
    int64_t high_since_{-1};
    int64_t last_reduction_{-1};
    int64_t last_high_sample_{-1};
    int high_samples_{0};
    std::string meter_diagnostic_;
    std::string reason_;
};

// Applies the guard's gain to a transmit frame, with a short ramp, and flags a
// headroom fault if a sample is out of range.
class K4TxAudio
{
public:
    void reset(float gain) { gain_ = gain; }
    bool process(std::vector<int16_t>& samples, K4TxControl& control, uint64_t generation);
private:
    float gain_{0.5f};
};

#endif // K4_TX_GUARD_H
