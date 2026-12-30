//=========================================================================
// Name:            K4RigController.cpp
// License:         GPL-3.0-or-later
//=========================================================================
#include "K4RigController.h"

#include "K4Protocol.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <cstdlib>

static int64_t nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

static LinkBandwidth::Kind bandwidthKind(IRigFrequencyController::Mode mode)
{
    switch (mode)
    {
    case IRigFrequencyController::USB:
    case IRigFrequencyController::LSB:  return LinkBandwidth::VOICE;
    case IRigFrequencyController::DIGU:
    case IRigFrequencyController::DIGL: return LinkBandwidth::DATA;
    default:                            return LinkBandwidth::OTHER;
    }
}

K4RigController::K4RigController(std::string host, int port, std::string password,
                                int encode_mode, int tx_level, bool encrypt)
    : control_(std::make_shared<K4TxControl>()), guard_(control_),
      host_(std::move(host)), password_(std::move(password)), port_(port),
      encodeMode_(encode_mode >= 2 && !codec_.available() ? 1 : encode_mode),
      txLevel_(tx_level), encrypt_(encrypt)
{
    control_->gain.store(startGain_());
    bandwidth_.ask = [this]() { transport_.sendCat("BW;IS;"); };
    bandwidth_.set = [this](int low, int high) {
        char cat[40];                        // both in tens of Hz
        std::snprintf(cat, sizeof(cat), "BW%04d;IS%04d;BW;IS;", (high - low) / 10, std::max(0, (low + high) / 20));
        transport_.sendCat(cat);
    };
    transport_.setOnCat([this](const std::string& c){ onCat_(c); });
    transport_.setOnAudio([this](const uint8_t* p, size_t n){ onAudio_(p, n); });
    transport_.setOnState([this](bool up){ onState_(up); });
    transport_.setLog([this](const std::string& m){ onLog_(m); });
}

// The K4 takes full scale to be far more than its DATA A input wants. 1/80 is
// what K4 Companion's TCI server (Dale Farnsworth, GPL-3.0-or-later) has at
// most, FT8 wanting about half of it, and RADE's peaks being some 4 dB lower.
float K4RigController::startGain_() const
{
    return std::min(K4TxGuard::maximum_gain, std::max(1, txLevel_) / 100.f / 80.f);
}

K4RigController::~K4RigController()
{
    onRigError.clear();
    onRigConnected.clear();
    onRigDisconnected.clear();
    onFreqModeChange.clear();
    onPttChange.clear();
    disconnect();
}

void K4RigController::connect()
{
    if (running_.exchange(true)) return;
    bandwidth_.begin();
    transport_.start(host_, port_, password_, encrypt_);
    pollThread_ = std::thread(&K4RigController::pollLoop_, this);
}

void K4RigController::disconnect()
{
    if (!running_.exchange(false)) return;
    endTx_();
    if (calibrationThread_.joinable()) calibrationThread_.join();
    if (pollThread_.joinable()) pollThread_.join();
    if (transport_.connected())
    {
        Mode mode;
        {
            std::lock_guard<std::mutex> lk(stateMutex_);
            mode = k4ToMode_(md_, dt_);
        }
        bandwidth_.restore(bandwidthKind(mode));
    }
    transport_.sendCat("RRN;");              // done with the remote session
    transport_.stop();
}

bool K4RigController::isConnected() { return transport_.connected(); }

int K4RigController::getRigResponseTimeMicroseconds() { return 100000; }

// ---------------------------------------------------------------- CAT in
void K4RigController::onState_(bool up)
{
    if (up)
    {
        connectProblemTold_.store(false);
        // As WSJT-Z and QK4 start a session: ready, the K4's own command set,
        // the audio encoding and packet size, then what we need to know. The K4
        // sends no audio until told. SL is said again since RDY can reset it.
        const std::string em = "EM" + std::to_string(encodeMode_) + ";";
        const std::string sl = "SL" + std::to_string(STREAMING_LATENCY) + ";";
        for (const std::string& c : { std::string("RDY;"), std::string("K41;"), std::string("ER1;"), em, sl,
                                      std::string("FA;FB;MD;DT;FT;TQ;TS;PC;SIRC1;"), sl })
            transport_.sendCat(c);
        bandwidth_.connected(nowMs());
        onRigConnected(this);
        return;
    }

    const bool wasTx = txActive_.exchange(false);
    {
        std::lock_guard<std::mutex> lk(guardMutex_);
        guard_.stop();
    }
    {
        std::lock_guard<std::mutex> lk(stateMutex_);
        tqTx_ = false;
    }
    if (wasTx && running_.load())
        onRigError(this, "The connection to the K4 was lost while transmitting. Turn PTT off.");
    onRigDisconnected(this);
}

void K4RigController::onLog_(const std::string& message)
{
    // Once, not at every retry.
    if (message.find("cannot") == std::string::npos && message.find("failed to accept") == std::string::npos)
        return;
    if (!connectProblemTold_.exchange(true))
        onRigError(this, message + ". FreeDV keeps trying.");
}

void K4RigController::onCat_(const std::string& batch)
{
    bool freqModeChanged = false, pttChanged = false, newPtt = false;
    std::string stopReason;
    size_t pos = 0;
    while (pos < batch.size())
    {
        size_t semi = batch.find(';', pos);
        std::string c = batch.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos);
        pos = (semi == std::string::npos) ? batch.size() : semi + 1;
        if (c.size() < 2) continue;

        std::lock_guard<std::mutex> lk(stateMutex_);
        if (c.compare(0, 2, "FA") == 0 && c.size() >= 3)
        {
            uint64_t hz = std::strtoull(c.c_str() + 2, nullptr, 10);
            if (hz && hz != freqHz_) { freqHz_ = hz; freqModeChanged = true; }
        }
        else if (c.compare(0, 2, "MD") == 0 && c.size() == 3 && c[2] != '$')
        {
            int md = c[2] - '0';
            if (md != md_) { md_ = md; freqModeChanged = true; }
            noteModeReadback_(k4ToMode_(md_, dt_));
        }
        else if (c.compare(0, 2, "DT") == 0 && c.size() == 3)
        {
            int dt = c[2] - '0';
            if (dt != dt_) { dt_ = dt; freqModeChanged = true; }
        }
        else if (c.compare(0, 2, "TQ") == 0 && c.size() >= 3)
        {
            bool tx = (c[2] == '1');
            if (tx != tqTx_) { tqTx_ = tx; pttChanged = true; newPtt = tx; }
        }
        else if (c.compare(0, 2, "TM") == 0)
        {
            // Transmit meter: feed the guard while transmitting.
            std::lock_guard<std::mutex> guard(guardMutex_);
            if (guard_.active())
            {
                const auto action = guard_.meter(c, nowMs());
                if (action == K4TxGuard::Action::Tripped) stopReason = guard_.reason();
                else if (action == K4TxGuard::Action::Calibrated) calibrated_.store(true);
            }
        }
        else if (c.size() == 6 && (c.compare(0, 2, "BW") == 0 || c.compare(0, 2, "IS") == 0) && c[2] != '$')
        {
            // (Asked for in this order.)
            const int hz = std::atoi(c.c_str() + 2) * 10;
            if (c[0] == 'B') bw_ = hz;
            else if ((is_ = hz) != 0) bandwidth_.report(is_ - bw_ / 2, is_ - bw_ / 2 + bw_);
        }
        else if (c == "TS0" || c == "TS1")
        {
            testMode_.store(c == "TS1" ? 1 : 0);
        }
        else if (c.compare(0, 2, "FT") == 0 && c.size() == 3)
        {
            split_ = c[2] == '1';
        }
    }

    if (freqModeChanged)
    {
        uint64_t hz;
        Mode mode;
        {
            std::lock_guard<std::mutex> lk(stateMutex_);
            hz = freqHz_;
            mode = k4ToMode_(md_, dt_);
        }
        if (hz) onFreqModeChange(this, hz, mode);
    }
    if (pttChanged) onPttChange(this, newPtt);
    if (!stopReason.empty()) stopTxFor_(stopReason);
}

void K4RigController::onAudio_(const uint8_t* payload, size_t n)
{
    if (txActive_.load() || calibrating_.load()) return;   // as WSJT-Z: nothing of ours is taken for a signal
    std::vector<int16_t> frame = codec_.decode(payload, n);
    if (frame.empty()) return;
    std::lock_guard<std::mutex> lk(rxMutex_);
    // Bound latency if nobody drains (~0.75 s of 12 kHz audio).
    const size_t cap = 9000;
    if (rxSamples_.size() + frame.size() > cap)
    {
        size_t drop = rxSamples_.size() + frame.size() - cap;
        rxSamples_.erase(rxSamples_.begin(),
                         rxSamples_.begin() + std::min(drop, rxSamples_.size()));
    }
    rxSamples_.insert(rxSamples_.end(), frame.begin(), frame.end());
}

// ---------------------------------------------------------------- CAT out
void K4RigController::setFrequency(uint64_t frequency, bool /*receiveOnly*/)
{
    noteRequestedFrequency_(frequency);
    char buf[24];
    std::snprintf(buf, sizeof(buf), "FA%011llu;", (unsigned long long)frequency);
    transport_.sendCat(std::string(buf) + "FA;");
}

void K4RigController::setMode(Mode mode, bool /*receiveOnly*/)
{
    switch (mode)
    {
    case USB:   transport_.sendCat("MD2;MD;DT;"); break;
    case LSB:   transport_.sendCat("MD1;MD;DT;"); break;
    case DIGU:  transport_.sendCat("MD6;DT0;MD;DT;"); break;   // DATA-A, upper
    case DIGL:  transport_.sendCat("MD9;DT0;MD;DT;"); break;   // DATA reverse
    case FM:    transport_.sendCat("MD4;MD;DT;"); break;
    case DIGFM: transport_.sendCat("MD4;MD;DT;"); break;
    case AM:    transport_.sendCat("MD5;MD;DT;"); break;
    default: break;                                      // UNKNOWN
    }
}

void K4RigController::requestCurrentFrequencyMode()
{
    transport_.sendCat("FA;MD;DT;");
}

// ---------------------------------------------------------------- PTT / TX
void K4RigController::ptt(bool state)
{
    setTransmitActive(state);
    if (state) beginTx_();
    else endTx_();
}

void K4RigController::beginTx_()
{
    if (txActive_.load() || !transport_.connected()) return;
    if (calibrating_.load())
    {
        onRigError(this, "The K4's level is being calibrated. Turn PTT off, and try again when it's done.");
        return;
    }
    bool split, data;
    {
        std::lock_guard<std::mutex> lk(stateMutex_);
        split = split_;
        data = md_ == 6 || md_ == 9;
    }
    if (split)
    {
        // It would transmit on VFO B, wherever that is.
        onRigError(this, "The K4 is in split, so FreeDV did not transmit. Turn split off at the K4, and turn PTT off here.");
        return;
    }
    if (data) transport_.sendCat("DT0;");    // DATA A, on whichever sideband it is

    {
        std::lock_guard<std::mutex> lk(txMutex_);
        txSamples_.clear();
    }
    uint64_t gen = generation_.fetch_add(1) + 1;
    {
        std::lock_guard<std::mutex> lk(guardMutex_);
        guard_.acknowledge();                // a new over: the last one's trip is done with
        // (The gain is kept from over to over, as the guard has left it.)
        if (!guard_.begin(gen, nowMs(), false)) return;
        txGain_.reset(control_->gain.load());
        txSeq_.store(0);
    }
    transport_.sendCat("TM1;TM;");           // the ALC readings that the guard needs
    txActive_.store(true);
    // The K4 is keyed by the audio's arrival: see writeTx().
}

void K4RigController::endTx_()
{
    if (!txActive_.exchange(false)) return;
    {
        std::lock_guard<std::mutex> lk(guardMutex_);
        guard_.stop();
    }
    transport_.sendCat("RX;TM0;TQ;");
    {
        std::lock_guard<std::mutex> lk(txMutex_);
        txSamples_.clear();
    }
    onPttChange(this, false);
}

void K4RigController::stopTxFor_(const std::string& reason)
{
    if (!txActive_.load()) return;
    endTx_();
    onRigError(this, reason + "\nTurn PTT off.");
}

void K4RigController::pushTxFrame_(std::vector<int16_t> mono)
{
    if (!txActive_.load() || mono.empty()) return;
    // The guard takes a sample at full scale for a fault: FreeDV's analog mode
    // can reach it.
    for (int16_t& x : mono) x = std::min<int16_t>(32766, std::max<int16_t>(-32766, x));
    if (!txGain_.process(mono, *control_, generation_.load()))
    {
        if (txActive_.load()) stopTxFor_("TX stopped: the transmit audio level was not valid.");
        return;
    }
    K4Protocol::Bytes data = codec_.encode(mono.data(), mono.size(), encodeMode_);
    if (data.empty())
    {
        stopTxFor_("TX stopped: the K4 audio could not be encoded.");
        return;
    }
    if (!txActive_.load()) return;           // unkeyed meanwhile: audio would key the K4 again
    if (transport_.sendAudioPacket(K4Protocol::build_audio_packet(
            data, txSeq_.fetch_add(1), (uint8_t)encodeMode_, (uint16_t)mono.size())))
    {
        std::lock_guard<std::mutex> lk(guardMutex_);
        guard_.audio_accepted(nowMs());
    }
}

// ---------------------------------------------------------------- calibration
void K4RigController::calibrate(CalibratedFn onDone)
{
    if (!transport_.connected() || txActive_.load() || calibrating_.exchange(true))
    {
        onDone(0, "FreeDV has to be connected to the K4, and receiving.");
        return;
    }
    if (calibrationThread_.joinable()) calibrationThread_.join();
    calibrationThread_ = std::thread([this, onDone]() {
        std::string problem;
        const int level = calibrate_(problem);
        calibrating_.store(false);
        onDone(level, problem);
    });
}

// Asks for it until the K4 says that it's so.
bool K4RigController::setTestMode_(bool on)
{
    testMode_.store(-1);
    for (int i = 0; i < 30 && running_.load(); ++i)
    {
        if (i % 10 == 0) transport_.sendCat(on ? "TS1;TS;" : "TS0;TS;");
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (testMode_.load() == (on ? 1 : 0)) return true;
    }
    return false;
}

int K4RigController::calibrate_(std::string& problem)
{
    using namespace std::chrono;

    testMode_.store(-1);
    transport_.sendCat("TS;");
    for (int i = 0; i < 30 && testMode_.load() < 0; ++i) std::this_thread::sleep_for(milliseconds(100));
    const int testBefore = testMode_.load();
    if (testBefore < 0 || !setTestMode_(true))
    {
        if (testBefore == 0) setTestMode_(false);
        problem = "The K4 did not confirm its TEST mode, so nothing was sent.";
        return 0;
    }

    int mode;
    {
        std::lock_guard<std::mutex> lk(stateMutex_);
        mode = md_;
    }
    const bool data = mode == 6 || mode == 9;
    transport_.sendCat(data ? "DT0;" : "MD6;DT0;MD;DT;");
    std::this_thread::sleep_for(milliseconds(500));

    const uint64_t gen = generation_.fetch_add(1) + 1;
    calibrated_.store(false);
    bool begun;
    float before;
    {
        std::lock_guard<std::mutex> lk(guardMutex_);
        before = control_->gain.load();
        guard_.acknowledge();
        begun = guard_.begin(gen, nowMs(), true);
        txGain_.reset(control_->gain.load());
        txSeq_.store(0);
    }
    transport_.sendCat("TM1;TM;");

    // RADE's peaks are about 4 dB below full scale.
    constexpr double AMPLITUDE = 0.63 * 32767, TONE = 2 * 3.14159265358979 * 1500 / 12000;
    double phase = 0;
    const auto period = microseconds((int64_t)frameSamples_ * 1000000 / 12000);
    auto next = steady_clock::now();
    for (int n = 0; begun && !calibrated_.load(); ++n)
    {
        if (!running_.load() || !transport_.connected()) { problem = "The connection to the K4 was lost."; break; }
        if (testMode_.load() != 1) { problem = "The K4's TEST mode was turned off, so calibration stopped."; break; }
        if (n % 4 == 0) transport_.sendCat("TM;");
        {
            std::lock_guard<std::mutex> lk(guardMutex_);
            guard_.tick(nowMs());
            if (guard_.latched()) { problem = guard_.reason(); break; }
        }
        std::vector<int16_t> tone(frameSamples_);
        for (auto& x : tone) { x = (int16_t)std::lround(AMPLITUDE * std::sin(phase)); phase = std::fmod(phase + TONE, 2 * 3.14159265358979); }
        if (!txGain_.process(tone, *control_, gen)) continue;    // the guard has just stopped it: says why above
        const K4Protocol::Bytes encoded = codec_.encode(tone.data(), tone.size(), encodeMode_);
        if (encoded.empty()) { problem = "The K4 audio could not be encoded."; break; }
        if (transport_.sendAudioPacket(K4Protocol::build_audio_packet(
                encoded, txSeq_.fetch_add(1), (uint8_t)encodeMode_, (uint16_t)tone.size())))
        {
            std::lock_guard<std::mutex> lk(guardMutex_);
            guard_.audio_accepted(nowMs());
        }
        next += period;
        std::this_thread::sleep_until(next);
    }

    float gain;
    {
        std::lock_guard<std::mutex> lk(guardMutex_);
        gain = control_->gain.load();
        guard_.stop();
        if (!calibrated_.load()) control_->gain.store(before);
    }
    transport_.sendCat("RX;TM0;TQ;");
    // Out of transmit, and what was on its way to the K4 gone, before TEST is
    // turned off: any later audio would go on the air.
    std::this_thread::sleep_for(milliseconds(800));
    transport_.sendCat("RX;");
    if (!data && mode > 0) transport_.sendCat("MD" + std::to_string(mode) + ";MD;DT;");
    if (testBefore == 0 && !setTestMode_(false))
        problem = "The K4 did not confirm that its TEST mode is off again. Check it before you transmit.";
    if (!calibrated_.load())
    {
        if (problem.empty()) problem = "Calibration could not be started.";
        return 0;
    }
    return std::max(1, (int)std::lround(gain * 80 * 100));
}

int64_t K4RigController::txLatencyMicroseconds()
{
    // Up to a frame waiting here, and the K4's own buffer (SL3).
    return 300000;
}

size_t K4RigController::readRx(int16_t* mono, size_t maxSamples)
{
    std::lock_guard<std::mutex> lk(rxMutex_);
    size_t got = std::min(maxSamples, rxSamples_.size());
    for (size_t i = 0; i < got; ++i) mono[i] = rxSamples_[i];
    rxSamples_.erase(rxSamples_.begin(), rxSamples_.begin() + got);
    return got;
}

void K4RigController::writeTx(const int16_t* mono, size_t n)
{
    if (!txActive_.load()) return;
    std::vector<std::vector<int16_t>> frames;
    {
        std::lock_guard<std::mutex> lk(txMutex_);
        txSamples_.insert(txSamples_.end(), mono, mono + n);
        const size_t fs = (size_t)frameSamples_;
        // Bound buffering if a TX frame can't be sent (~1 s backlog cap).
        if (txSamples_.size() > fs * 20)
            txSamples_.erase(txSamples_.begin(), txSamples_.end() - fs * 20);
        while (txSamples_.size() >= fs)
        {
            frames.emplace_back(txSamples_.begin(), txSamples_.begin() + fs);
            txSamples_.erase(txSamples_.begin(), txSamples_.begin() + fs);
        }
    }
    for (auto& f : frames) pushTxFrame_(std::move(f));   // encode/send outside txMutex_
}

// ---------------------------------------------------------------- poll
void K4RigController::pollLoop_()
{
    int64_t lastKeepalive = 0;
    while (running_.load())
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        if (!transport_.connected()) continue;
        int64_t t = nowMs();
        if (txActive_.load())
        {
            std::string reason;
            bool silent;
            {
                std::lock_guard<std::mutex> lk(guardMutex_);
                silent = guard_.meter_age(t) >= 750;
                if (guard_.tick(t) == K4TxGuard::Action::Tripped) reason = guard_.reason();
            }
            if (!reason.empty()) stopTxFor_(reason);
            // No readings: in case the K4 has stopped sending them, ask for them anew.
            else transport_.sendCat(silent ? "TM1;TM;" : "TM;");
        }
        {
            Mode mode;
            {
                std::lock_guard<std::mutex> lk(stateMutex_);
                mode = k4ToMode_(md_, dt_);
            }
            bandwidth_.tick(t, bandwidthKind(mode), txActive_.load() || calibrating_.load());
        }
        if (t - lastKeepalive >= 1000)           // keep-alive + state refresh
        {
            lastKeepalive = t;
            transport_.sendCat("PING" + std::to_string(std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count()) + ";");
            transport_.sendCat("FA;MD;DT;FT;TQ;");
        }
    }
}

IRigFrequencyController::Mode K4RigController::k4ToMode_(int md, int dt)
{
    switch (md)
    {
    case 1: return LSB;
    case 2: return USB;
    case 4: return FM;
    case 5: return AM;
    case 6: return DIGU;                 // DATA-A (upper); dt distinguishes sub-mode
    case 9: return DIGL;                 // DATA reverse
    default: (void)dt; return UNKNOWN;   // 3/7 = CW/CW-R
    }
}
