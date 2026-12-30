//=========================================================================
// Name:            TciRigController.h
// Purpose:         FreeDV rig controller driving a TCI server (K3 via k3panel,
//                  FT-991a via FT-991a-Companion, K4 via K4 Companion). Implements FreeDV's frequency
//                  and PTT controller interfaces on top of TciClient, and
//                  LinkAudioIO for receive and transmit audio.
// License:         LGPL-2.1-or-later, to match freedv-gui.
//=========================================================================
#ifndef TCI_RIG_CONTROLLER_H
#define TCI_RIG_CONTROLLER_H

#include <string>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <vector>
#include <cstdint>

#include "IRigFrequencyController.h"
#include "IRigPttController.h"
#include "LinkAudioIO.h"
#include "LinkBandwidth.h"
#include "TciClient.h"

class TciRigController : public IRigFrequencyController,
                         public IRigPttController,
                         public LinkAudioIO
{
public:
    TciRigController(std::string host, int port);
    virtual ~TciRigController();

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

    // LinkAudioIO: mono at 48 kHz, a rate every TCI server offers.
    static constexpr int AUDIO_RATE = 48000;
    virtual int linkSampleRate() const override { return AUDIO_RATE; }
    virtual size_t readRx(int16_t* mono, size_t maxSamples) override;
    virtual void writeTx(const int16_t* mono, size_t n) override;
    virtual int64_t txLatencyMicroseconds() override;

private:
    struct TxRequest { uint32_t receiver, rate, samples; };

    void onBinary_(const uint8_t* data, size_t n);
    void onLog_(const std::string& message);
    void answerTxRequests_();
    void clearTx_();
    void checkTx_();
    void onText_(const std::string& message);
    void onState_(bool up);
    static Mode tciToMode_(const std::string& m);
    static const char* modeToTci_(Mode m);

    TciClient client_;
    std::string host_;
    int port_;

    LinkBandwidth bandwidth_;

    std::mutex mutex_;
    uint64_t freqHz_;
    Mode mode_;
    bool pttActive_;                         // as the server reports it

    // Whether FreeDV wants to transmit, and how far the server has gone along.
    std::atomic<bool> txWanted_{false};
    std::atomic<bool> txConfirmed_{false};
    std::atomic<bool> txProblemTold_{false};
    std::atomic<int64_t> txAskedAtMs_{0};     // PTT, then each request for audio
    std::atomic<bool> connectProblemTold_{false};

    std::mutex rxMutex_;
    std::deque<int16_t> rxSamples_;
    std::atomic<int64_t> rxSilentUntilMs_{0};  // after transmitting: see onBinary_()

    std::mutex txSendMutex_;                 // keeps answers in order; taken before txMutex_
    std::mutex txMutex_;
    std::deque<int16_t> txSamples_;
    std::deque<TxRequest> txRequests_;
    bool txStarted_{false};                  // the server has asked for audio in this over
};

#endif // TCI_RIG_CONTROLLER_H
