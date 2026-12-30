//=========================================================================
// Name:            K4TxGuard.cpp
// License:         GPL-3.0-or-later (ported from K4-WSJTX by worldwidedx).
//=========================================================================
#include "K4TxGuard.h"

#include <algorithm>
#include <cmath>
#include <cctype>

constexpr float K4TxGuard::minimum_gain;
constexpr float K4TxGuard::calibration_start_gain;
constexpr float K4TxGuard::maximum_gain;
constexpr int K4TxGuard::reduce_alc;
constexpr int K4TxGuard::target_alc;
constexpr int K4TxGuard::stop_alc;
constexpr int K4TxGuard::meter_timeout_ms;
constexpr int K4TxGuard::over_meter_timeout_ms;

namespace {
constexpr float one_db{1.12201845f};
constexpr float three_db{1.41421356f};
template<typename T> T clampv(T lo, T x, T hi) { return std::max(lo, std::min(x, hi)); }
}

bool K4TxGuard::begin(uint64_t generation, int64_t now, bool calibration)
{
    if (active_ || latched_ || !generation) return false;
    generation_ = generation;
    active_ = true;
    calibrating_ = calibration;
    started_ = adjusted_ = last_meter_ = now;
    stable_since_ = first_audio_ = last_audio_ = high_since_ = -1;
    last_reduction_ = last_high_sample_ = -1;
    high_samples_ = 0;
    meter_diagnostic_.clear();
    below_target_seen_ = false;
    reason_.clear();
    control_->audio_fault.store(0, std::memory_order_release);
    control_->calibrating.store(calibration, std::memory_order_release);
    float gain = control_->gain.load(std::memory_order_relaxed);
    control_->gain.store(calibration ? calibration_start_gain
                         : (std::isfinite(gain) ? clampv(minimum_gain, gain, maximum_gain)
                                                : minimum_gain),
                         std::memory_order_release);
    control_->generation.store(generation, std::memory_order_release);
    return true;
}

void K4TxGuard::stop()
{
    control_->close(generation_);
    control_->calibrating.store(false, std::memory_order_release);
    active_ = false;
}

void K4TxGuard::acknowledge()
{
    if (!active_) { latched_ = false; reason_.clear(); }
}

void K4TxGuard::audio_accepted(int64_t now)
{
    if (!active_) return;
    if (first_audio_ < 0) { first_audio_ = now; adjusted_ = now; }
    last_audio_ = now;
}

K4TxGuard::Action K4TxGuard::trip(const std::string& reason)
{
    if (!active_) return Action::None;
    stop();
    latched_ = true;
    reason_ = reason + (meter_diagnostic_.empty() ? std::string() : "\n" + meter_diagnostic_);
    return Action::Tripped;
}

K4TxGuard::Action K4TxGuard::tick(int64_t now)
{
    if (!active_) return Action::None;
    if (control_->audio_fault.load(std::memory_order_acquire) == generation_)
        return trip("TX stopped: digital audio exceeded its headroom limit.");
    if (!control_->allows(generation_))
        return trip("TX stopped: digital audio was cancelled.");
    if (now < last_meter_ || now - last_meter_ >= (calibrating_ ? meter_timeout_ms : over_meter_timeout_ms))
        return trip("TX stopped: fresh K4 ALC readings are unavailable.");
    if (high_samples_ >= 3 && high_since_ >= 0 && now - high_since_ >= 1500)
        return trip("TX stopped: ALC stayed high after automatic reduction.");
    if (calibrating_ && now - started_ >= 30000)
        return trip("Calibration stopped: a stable audio level could not be established.");
    if (now - (last_audio_ < 0 ? started_ : last_audio_) >= 1500)
        return trip(calibrating_ ? "Calibration stopped: the test tone is not streaming."
                                 : "TX stopped: transmit audio is not streaming.");
    return Action::None;
}

K4TxGuard::Action K4TxGuard::meter(const std::string& command, int64_t now)
{
    if (!active_ || command.rfind("TM", 0) != 0 || command == "TM0" || command == "TM1")
        return Action::None;
    if (command.size() != 14)
        return trip("TX stopped: the K4 returned an invalid ALC meter response.");
    for (size_t i = 2; i < command.size(); ++i)
        if (!std::isdigit((unsigned char)command[i]))
            return trip("TX stopped: the K4 returned an invalid ALC meter response.");
    if (tick(now) == Action::Tripped) return Action::Tripped;
    last_meter_ = now;
    int alc = std::stoi(command.substr(2, 3));
    int compression = std::stoi(command.substr(5, 3));
    int rf = std::stoi(command.substr(8, 3));
    {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%s; - raw ALC %d - drive %.1f dB",
                      command.c_str(), alc, 20.0 * std::log10(control_->gain.load()));
        meter_diagnostic_ = buf;
    }
    if (calibrating_ && rf > 0)
        return trip("Calibration stopped: RF output was reported in K4 TEST mode.");
    if (compression > 0)
        return trip("TX stopped: speech compression detected. Use DATA-A, compression off.");
    if (alc >= stop_alc)
        return trip("TX stopped: K4 ALC is excessively high. Check the radio's input level.");

    if (calibrating_ && (first_audio_ < 0 || now - first_audio_ < 600 || now - adjusted_ < 600))
    {
        high_since_ = stable_since_ = last_high_sample_ = -1;
        high_samples_ = 0;
        return Action::None;
    }

    if (alc < reduce_alc)
    {
        high_since_ = last_high_sample_ = -1;
        high_samples_ = 0;
        if (calibrating_)
        {
            if (first_audio_ < 0 || now - first_audio_ < 600 ||
                now - last_audio_ > 500 || now - adjusted_ < 600)
            { stable_since_ = -1; return Action::None; }
            if (alc >= target_alc && !below_target_seen_)
            {
                stable_since_ = -1;
                float gain = control_->gain.load();
                if (gain <= minimum_gain)
                    return trip("Calibration stopped: ALC remains high at the resolution limit.");
                control_->gain.store(std::max(minimum_gain, gain / one_db), std::memory_order_release);
                adjusted_ = now;
            }
            else if (alc >= target_alc)
            {
                if (stable_since_ < 0) stable_since_ = now;
                if (now - stable_since_ >= 1200) return Action::Calibrated;
            }
            else
            {
                stable_since_ = -1;
                below_target_seen_ = true;
                if (now - adjusted_ >= 600)
                {
                    float gain = control_->gain.load();
                    if (gain >= maximum_gain)
                        return trip("Calibration stopped: safe audio limit reached.");
                    control_->gain.store(std::min(maximum_gain, gain * (alc >= 3 ? one_db : three_db)),
                                         std::memory_order_release);
                    adjusted_ = now;
                }
            }
        }
        return Action::None;
    }

    stable_since_ = -1;
    if (high_since_ < 0) high_since_ = now;
    if (last_high_sample_ < 0 || now - last_high_sample_ >= 200)
    { ++high_samples_; last_high_sample_ = now; }
    if (last_reduction_ >= 0 && now - last_reduction_ < 400)
        return Action::None;
    float gain = control_->gain.load(std::memory_order_relaxed);
    if (gain <= minimum_gain)
    {
        if (high_samples_ >= 3 && now - high_since_ >= 600)
            return trip("TX stopped: ALC remains high at the resolution limit.");
        return Action::None;
    }
    control_->gain.store(std::max(minimum_gain, gain / (alc > reduce_alc ? three_db : one_db)),
                         std::memory_order_release);
    adjusted_ = last_reduction_ = now;
    if (calibrating_) { high_since_ = last_high_sample_ = -1; high_samples_ = 0; }
    return Action::Reduced;
}

bool K4TxAudio::process(std::vector<int16_t>& samples, K4TxControl& control, uint64_t generation)
{
    if (!control.allows(generation)) return false;
    float target = control.gain.load(std::memory_order_acquire);
    bool valid = std::isfinite(target) && target >= 0.f && target <= 0.5f &&
                 std::isfinite(gain_) && gain_ >= 0.f && gain_ <= 0.5f;
    for (int16_t s : samples) valid = valid && std::abs((int)s) < 32767;
    if (!valid)
    {
        control.audio_fault.store(generation, std::memory_order_release);
        control.close(generation);
        return false;
    }
    float next = control.calibrating.load(std::memory_order_acquire) ? target : std::min(gain_, target);
    int ramp = std::min((int)60, (int)samples.size());
    float previous = gain_;
    for (int i = 0; i < (int)samples.size(); ++i)
    {
        float g = i < ramp ? previous + (next - previous) * (i + 1) / ramp : next;
        samples[i] = (int16_t)std::lround(samples[i] * g);
    }
    gain_ = next;
    return control.allows(generation);
}
