//=========================================================================
// Name:            K4RigController.h
// Purpose:         FreeDV rig controller for a direct Elecraft K4 Remote link.
//                  Owns the K4 transport, audio codec and TX guard; implements
//                  FreeDV's frequency + PTT interfaces; runs the 1 s keep-alive
//                  and CAT polling. What is sent, and when, follows WSJT-Z's
//                  K4RemoteTransceiver. LinkAudioDevice moves the audio.
// License:         GPL-3.0-or-later (uses the K4-WSJTX-derived K4 stack).
//=========================================================================
#ifndef K4_RIG_CONTROLLER_H
#define K4_RIG_CONTROLLER_H

#include <string>
#include <vector>
#include <deque>
#include <mutex>
#include <atomic>
#include <thread>
#include <cstdint>
#include <functional>
#include <memory>

#include "IRigFrequencyController.h"
#include "IRigPttController.h"
#include "LinkAudioIO.h"
#include "LinkBandwidth.h"
#include "K4Transport.h"
#include "K4AudioCodec.h"
#include "K4TxGuard.h"

class K4RigController : public IRigFrequencyController,
                        public IRigPttController,
                        public LinkAudioIO
{
public:
    // encode_mode: 0/1 raw (EM1, 16 bits, is the default: about 400 kbit/s each
    // way, and nothing lost), 2/3 Opus. tx_level: percent, 100 suiting a DATA A
    // signal about at the K4's ALC threshold.
    K4RigController(std::string host, int port, std::string password,
                    int encode_mode = 1, int tx_level = 100, bool encrypt = false);
    virtual ~K4RigController();

    // The receive bandwidth in Hz while connected, 0 to leave the radio's alone.
    // Before connect(). See LinkBandwidth.
    void setReceiveBandwidth(int hz) { bandwidth_.want(hz); }

    // IRigController
    virtual void connect() override;
    virtual void disconnect() override;
    virtual bool isConnected() override;

    // IRigPttController
    virtual void ptt(bool state) override;
    virtual int getRigResponseTimeMicroseconds() override;

    // IRigFrequencyController
    virtual void setFrequency(uint64_t frequency, bool receiveOnly = false) override;
    virtual void setMode(IRigFrequencyController::Mode mode, bool receiveOnly = false) override;
    virtual void requestCurrentFrequencyMode() override;

    // ----- LinkAudioIO (used by LinkAudioDevice) -----
    // K4 Remote audio is always 12 kHz mono.
    virtual int linkSampleRate() const override { return 12000; }
    // Drain up to maxSamples of decoded RX mono; returns how many were available.
    virtual size_t readRx(int16_t* mono, size_t maxSamples) override;
    // Buffer mono TX samples; whole frames are encoded, guarded and sent.
    virtual void writeTx(const int16_t* mono, size_t n) override;
    virtual int64_t txLatencyMicroseconds() override;

    // Finds the TX level that holds the K4's ALC at 5, with a tone at the level
    // of RADE's peaks, in the K4's TEST mode: nothing goes on the air. Needs a
    // connection. onDone is called from another thread: with the level (percent),
    // or 0 and what went wrong. Takes some seconds, and 30 at most.
    typedef std::function<void(int level, const std::string& problem)> CalibratedFn;
    void calibrate(CalibratedFn onDone);

    bool transmitting() const { return txActive_.load(); }

private:
    void onCat_(const std::string& batch);
    void onAudio_(const uint8_t* payload, size_t n);
    void onState_(bool up);
    void pollLoop_();
    void onLog_(const std::string& message);
    void beginTx_();
    void endTx_();
    int calibrate_(std::string& problem);
    bool setTestMode_(bool on);
    void stopTxFor_(const std::string& reason);     // end it, and tell the operator why
    // Encode + guard + send one whole 12 kHz mono TX frame. No-op unless TX active.
    void pushTxFrame_(std::vector<int16_t> mono);
    float startGain_() const;
    static Mode k4ToMode_(int md, int dt);

    K4Transport transport_;
    K4AudioCodec codec_;
    std::shared_ptr<K4TxControl> control_;
    std::mutex guardMutex_;                // the guard is used from four threads
    K4TxGuard guard_;
    K4TxAudio txGain_;

    LinkBandwidth bandwidth_;
    int bw_{0}, is_{0};                    // Hz: bandwidth and its center, as last read

    std::string host_, password_;
    int port_;
    int encodeMode_;
    int txLevel_;
    bool encrypt_;
    // What goes with the SL3 asked for in onState_(): 60 ms.
    static constexpr int STREAMING_LATENCY = 3;
    static constexpr int frameSamples_ = 720;

    std::thread pollThread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> txActive_{false};
    std::atomic<uint64_t> generation_{0};
    std::atomic<uint8_t> txSeq_{0};

    std::mutex stateMutex_;
    uint64_t freqHz_{0};
    int md_{0}, dt_{0};
    bool tqTx_{false};
    bool split_{false};
    std::atomic<bool> connectProblemTold_{false};

    std::thread calibrationThread_;
    std::atomic<bool> calibrating_{false};
    std::atomic<bool> calibrated_{false};
    std::atomic<int> testMode_{-1};        // the K4's TEST: 0, 1, or -1 when not known

    std::mutex rxMutex_;
    std::deque<int16_t> rxSamples_;        // decoded 12 kHz mono, drained by readRx
    std::mutex txMutex_;
    std::deque<int16_t> txSamples_;        // mono awaiting a whole frame to encode
};

#endif // K4_RIG_CONTROLLER_H
