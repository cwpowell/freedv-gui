//=========================================================================
// Name:            TciRigController.cpp
// License:         LGPL-2.1-or-later, to match freedv-gui.
//=========================================================================
#include "TciRigController.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace {

// A TCI binary block: 16 little-endian 32-bit words, then the samples.
constexpr size_t HEADER_WORDS = 16;
constexpr size_t HEADER_BYTES = HEADER_WORDS * 4;
enum HeaderWord { RECEIVER = 0, RATE = 1, FORMAT = 2, LENGTH = 5, TYPE = 6, CHANNELS = 7 };
constexpr uint32_t FORMAT_INT16 = 0, FORMAT_FLOAT32 = 3;
constexpr uint32_t TYPE_RX_AUDIO = 1, TYPE_TX_AUDIO = 2, TYPE_TX_CHRONO = 3;

constexpr size_t MS = TciRigController::AUDIO_RATE / 1000;
constexpr size_t RX_CAP = 1000 * MS;         // only reached if nobody reads
constexpr size_t TX_CAP = 500 * MS;
constexpr size_t TX_PREROLL = 40 * MS;       // kept until the server first asks
constexpr int64_t SERVER_LEAD_US = 200000;   // the panels keep 120 ms in hand, plus some margin
constexpr int64_t TX_START_TIMEOUT_MS = 2000;
constexpr int64_t TX_STALL_TIMEOUT_MS = 1000;
constexpr int64_t RX_SILENT_AFTER_TX_MS = 700;

uint32_t word(const uint8_t* p, size_t index)
{
    p += index * 4;
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void putWord(std::vector<uint8_t>& out, size_t index, uint32_t v)
{
    for (int i = 0; i < 4; ++i) out[index * 4 + i] = (uint8_t)(v >> (8 * i));
}

int64_t nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

LinkBandwidth::Kind bandwidthKind(IRigFrequencyController::Mode mode)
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

} // namespace

TciRigController::TciRigController(std::string host, int port)
    : host_(std::move(host)), port_(port), freqHz_(0), mode_(UNKNOWN), pttActive_(false)
{
    bandwidth_.ask = [this]() { client_.sendText("rx_filter_band:0;"); };
    bandwidth_.set = [this](int low, int high) {
        client_.sendText("rx_filter_band:0," + std::to_string(low) + "," + std::to_string(high) + ";");
    };
    client_.setOnText([this](const std::string& m){ onText_(m); });
    client_.setOnBinary([this](const uint8_t* d, size_t n){ onBinary_(d, n); });
    client_.setOnState([this](bool up){ onState_(up); });
    client_.setLog([this](const std::string& m){ onLog_(m); });
}

TciRigController::~TciRigController()
{
    onRigError.clear();
    onRigConnected.clear();
    onRigDisconnected.clear();
    onFreqModeChange.clear();
    onPttChange.clear();
    disconnect();
}

void TciRigController::connect()
{
    bandwidth_.begin();
    client_.start(host_, port_);
}

void TciRigController::disconnect()
{
    if (client_.connected())
    {
        Mode mode;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            mode = mode_;
        }
        bandwidth_.restore(bandwidthKind(mode));
    }
    client_.stop();
}

bool TciRigController::isConnected()
{
    return client_.connected();
}

int TciRigController::getRigResponseTimeMicroseconds()
{
    // A networked rig: allow ~100 ms between keying and transmit audio.
    return 100000;
}

void TciRigController::ptt(bool state)
{
    setTransmitActive(state);            // base: freq readbacks during TX are provisional
    txWanted_.store(false);
    clearTx_();
    txConfirmed_.store(false);
    txProblemTold_.store(false);
    txAskedAtMs_.store(nowMs());
    if (!state) rxSilentUntilMs_.store(nowMs() + RX_SILENT_AFTER_TX_MS);
    txWanted_.store(state);
    // "tci" says that the audio comes over TCI too; without it, ExpertSDR would
    // transmit its microphone.
    client_.sendText(state ? "trx:0,true,tci;" : "trx:0,false;");
}

void TciRigController::setFrequency(uint64_t frequency, bool /*receiveOnly*/)
{
    noteRequestedFrequency_(frequency);
    client_.sendText("vfo:0,0," + std::to_string(frequency) + ";");
}

void TciRigController::setMode(Mode mode, bool /*receiveOnly*/)
{
    const char* name = modeToTci_(mode);
    if (name) client_.sendText(std::string("modulation:0,") + name + ";");
}

void TciRigController::requestCurrentFrequencyMode()
{
    client_.sendText("vfo:0,0;");
    client_.sendText("modulation:0;");
}

void TciRigController::onState_(bool up)
{
    {
        std::lock_guard<std::mutex> lk(rxMutex_);
        rxSamples_.clear();
    }
    clearTx_();
    if (up)
    {
        connectProblemTold_.store(false);
        client_.sendText("audio_samplerate:" + std::to_string(AUDIO_RATE) + ";");
        client_.sendText("audio_start:0;");
        bandwidth_.connected(nowMs());
        onRigConnected(this);
        requestCurrentFrequencyMode();
    }
    else
    {
        // The server unkeys when its client goes away, and nothing keys it
        // again after a reconnection: the operator does that.
        {
            std::lock_guard<std::mutex> lk(mutex_);
            pttActive_ = false;
        }
        if (txWanted_.exchange(false))
            onRigError(this, "The TCI connection was lost while transmitting. Turn PTT off.");
        onRigDisconnected(this);
    }
}

void TciRigController::onLog_(const std::string& message)
{
    bool failed = message.find("cannot") != std::string::npos
               || message.find("failed") != std::string::npos;
    // Once, not at every retry.
    if (failed && !connectProblemTold_.exchange(true))
        onRigError(this, message +
            ". Check that the panel is running and its TCI server is on. FreeDV keeps trying.");
}

void TciRigController::onText_(const std::string& message)
{
    // A message may carry several ';'-separated TCI commands.
    bool freqModeChanged = false;
    bool pttChanged = false;
    bool newPtt = false;

    size_t pos = 0;
    while (pos < message.size())
    {
        size_t semi = message.find(';', pos);
        std::string cmd = message.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos);
        pos = (semi == std::string::npos) ? message.size() : semi + 1;
        if (cmd.empty()) continue;

        size_t colon = cmd.find(':');
        std::string name = cmd.substr(0, colon);
        std::vector<std::string> args;
        if (colon != std::string::npos)
        {
            size_t a = colon + 1;
            while (a <= cmd.size())
            {
                size_t comma = cmd.find(',', a);
                args.push_back(cmd.substr(a, comma == std::string::npos ? std::string::npos : comma - a));
                if (comma == std::string::npos) break;
                a = comma + 1;
            }
        }

        std::lock_guard<std::mutex> lk(mutex_);
        if (name == "vfo" && args.size() >= 3 && args[0] == "0" && args[1] == "0")
        {
            uint64_t hz = std::strtoull(args[2].c_str(), nullptr, 10);
            if (hz && hz != freqHz_) { freqHz_ = hz; freqModeChanged = true; }
        }
        else if (name == "dds" && args.size() >= 2 && args[0] == "0")
        {
            uint64_t hz = std::strtoull(args[1].c_str(), nullptr, 10);
            if (hz && hz != freqHz_) { freqHz_ = hz; freqModeChanged = true; }
        }
        else if (name == "modulation" && args.size() >= 2 && args[0] == "0")
        {
            Mode m = tciToMode_(args[1]);
            noteModeReadback_(m);
            if (m != mode_) { mode_ = m; freqModeChanged = true; }
        }
        else if (name == "rx_filter_band" && args.size() >= 3 && args[0] == "0")
        {
            bandwidth_.report(std::atoi(args[1].c_str()), std::atoi(args[2].c_str()));
        }
        else if (name == "trx" && args.size() >= 2 && args[0] == "0")
        {
            bool tx = (args[1] == "true");
            if (tx != pttActive_) { pttActive_ = tx; pttChanged = true; newPtt = tx; }
        }
    }

    if (freqModeChanged)
    {
        uint64_t hz;
        Mode mode;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            hz = freqHz_;
            mode = mode_;
        }
        onFreqModeChange(this, hz, mode);
    }
    if (pttChanged)
    {
        onPttChange(this, newPtt);
    }
}

// ---------------------------------------------------------------- audio
void TciRigController::onBinary_(const uint8_t* data, size_t n)
{
    if (n < HEADER_BYTES) return;
    const uint32_t type = word(data, TYPE);
    const uint32_t rate = word(data, RATE);
    const uint32_t length = word(data, LENGTH);      // samples over all channels
    const uint32_t channels = word(data, CHANNELS) == 1 ? 1 : 2;

    if (type == TYPE_TX_CHRONO)
    {
        if (!txWanted_.load() || rate != (uint32_t)AUDIO_RATE || length == 0 || length > TX_CAP)
            return;
        {
            std::lock_guard<std::mutex> lk(txMutex_);
            txStarted_ = true;
            txAskedAtMs_.store(nowMs());
            txConfirmed_.store(true);
            if (txRequests_.size() < 200)
                txRequests_.push_back({ word(data, RECEIVER), rate, length });
        }
        answerTxRequests_();
        return;
    }

    if (type != TYPE_RX_AUDIO || word(data, RECEIVER) != 0 || rate != (uint32_t)AUDIO_RATE)
        return;

    const uint32_t format = word(data, FORMAT);
    if (format != FORMAT_FLOAT32 && format != FORMAT_INT16) return;
    const size_t width = format == FORMAT_FLOAT32 ? 4 : 2;
    const size_t frames = std::min((n - HEADER_BYTES) / width, (size_t)length) / channels;
    const uint8_t* p = data + HEADER_BYTES;

    // While transmitting, what comes back is the radio's own transmit monitor,
    // if it's turned up, and it keeps coming for a while after unkeying: it's a
    // network's delay behind. FreeDV would lock on to it and play the
    // operator's own voice, so silence is passed on instead.
    const bool silent = txWanted_.load() || nowMs() < rxSilentUntilMs_.load();

    std::lock_guard<std::mutex> lk(rxMutex_);
    for (size_t i = 0; i < frames; ++i, p += width * channels)     // the left channel
    {
        if (silent)
        {
            rxSamples_.push_back(0);
        }
        else if (format == FORMAT_FLOAT32)
        {
            float x;
            std::memcpy(&x, p, 4);
            if (!std::isfinite(x)) x = 0.f;
            rxSamples_.push_back((int16_t)std::lround(std::clamp(x, -1.f, 1.f) * 32767.f));
        }
        else
        {
            rxSamples_.push_back((int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)));
        }
    }
    if (rxSamples_.size() > RX_CAP)
        rxSamples_.erase(rxSamples_.begin(), rxSamples_.end() - RX_CAP);
}

size_t TciRigController::readRx(int16_t* mono, size_t maxSamples)
{
    // (Here since it's called all the time, whether or not audio arrives.)
    {
        Mode mode;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            mode = mode_;
        }
        if (client_.connected()) bandwidth_.tick(nowMs(), bandwidthKind(mode), txWanted_.load());
    }
    std::lock_guard<std::mutex> lk(rxMutex_);
    const size_t got = std::min(maxSamples, rxSamples_.size());
    std::copy(rxSamples_.begin(), rxSamples_.begin() + got, mono);
    rxSamples_.erase(rxSamples_.begin(), rxSamples_.begin() + got);
    return got;
}

void TciRigController::writeTx(const int16_t* mono, size_t n)
{
    if (!txWanted_.load()) return;
    {
        std::lock_guard<std::mutex> lk(txMutex_);
        txSamples_.insert(txSamples_.end(), mono, mono + n);
        const size_t cap = txStarted_ ? TX_CAP : TX_PREROLL;
        if (txSamples_.size() > cap)
            txSamples_.erase(txSamples_.begin(), txSamples_.end() - cap);
    }
    answerTxRequests_();
    checkTx_();
}

// The server asks for transmit audio, and gets exactly as much as it asked
// for. A request waits here until there is that much.
void TciRigController::answerTxRequests_()
{
    std::lock_guard<std::mutex> order(txSendMutex_);
    while (txWanted_.load())
    {
        std::vector<uint8_t> out;
        {
            std::lock_guard<std::mutex> lk(txMutex_);
            if (txRequests_.empty()) return;
            const TxRequest request = txRequests_.front();
            const size_t frames = request.samples / 2;
            if (txSamples_.size() < frames) return;
            txRequests_.pop_front();

            out.assign(HEADER_BYTES + frames * 2 * 4, 0);
            putWord(out, RECEIVER, request.receiver);
            putWord(out, RATE, request.rate);
            putWord(out, FORMAT, FORMAT_FLOAT32);
            putWord(out, LENGTH, (uint32_t)(frames * 2));
            putWord(out, TYPE, TYPE_TX_AUDIO);
            putWord(out, CHANNELS, 2);
            uint8_t* p = out.data() + HEADER_BYTES;
            for (size_t i = 0; i < frames; ++i, p += 8)
            {
                const float x = txSamples_[i] / 32768.f;
                std::memcpy(p, &x, 4);
                std::memcpy(p + 4, &x, 4);
            }
            txSamples_.erase(txSamples_.begin(), txSamples_.begin() + frames);
        }
        client_.sendBinary(out.data(), out.size());
    }
}

void TciRigController::clearTx_()
{
    std::lock_guard<std::mutex> lk(txMutex_);
    txSamples_.clear();
    txRequests_.clear();
    txStarted_ = false;
}

int64_t TciRigController::txLatencyMicroseconds()
{
    std::lock_guard<std::mutex> lk(txMutex_);
    return (int64_t)txSamples_.size() * 1000000 / AUDIO_RATE + SERVER_LEAD_US;
}

// A server that won't transmit (the panel is already keyed, or its audio is
// off) just answers trx:0,false. Say so, or FreeDV would seem to be on the air.
// trx:0,true isn't proof either: it is also sent when the operator keys the
// radio. Only being asked for audio shows that FreeDV is what's transmitting.
void TciRigController::checkTx_()
{
    if (!txWanted_.load()) return;
    const bool started = txConfirmed_.load();
    if (nowMs() - txAskedAtMs_.load() < (started ? TX_STALL_TIMEOUT_MS : TX_START_TIMEOUT_MS)) return;
    if (txProblemTold_.exchange(true)) return;
    if (started)
        onRigError(this, "The panel stopped transmitting. Its log gives the reason. Turn PTT off.");
    else
        onRigError(this, "The panel did not start transmitting. Check that it is connected to the "
                         "radio, its audio is running and nothing else is keying. Its log gives the "
                         "reason. Turn PTT off.");
}

IRigFrequencyController::Mode TciRigController::tciToMode_(const std::string& m)
{
    if (m == "usb")  return USB;
    if (m == "digu") return DIGU;
    if (m == "lsb")  return LSB;
    if (m == "digl") return DIGL;
    if (m == "fm" || m == "nfm") return FM;
    if (m == "am")   return AM;
    return UNKNOWN;                           // cw and anything else
}

const char* TciRigController::modeToTci_(Mode m)
{
    switch (m)
    {
    case USB:   return "usb";
    case DIGU:  return "digu";
    case LSB:   return "lsb";
    case DIGL:  return "digl";
    case FM:    return "nfm";
    case DIGFM: return "nfm";
    case AM:    return "am";
    default:    return nullptr;               // UNKNOWN: leave the radio alone
    }
}
