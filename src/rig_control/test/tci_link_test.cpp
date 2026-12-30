// tci_link_test.cpp - drives TciRigController and LinkAudioDevice the way
// FreeDV does, for test/tci_link_test.py. No GUI, sound card or radio.
// Usage: tci_link_test <port> <rx.raw> ; commands on stdin: tx, rx, freq N, quit
#include "TciRigController.h"
#include "LinkAudioDevice.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

static std::atomic<bool> tone{false};
static void say(const std::string& s) { printf("%s\n", s.c_str()); fflush(stdout); }

int main(int argc, char** argv)
{
    if (argc < 3) return 2;
    FILE* rx = fopen(argv[2], "wb");
    auto rig = std::make_shared<TciRigController>("127.0.0.1", atoi(argv[1]));
    rig->onRigConnected += [](IRigController*) { say("connected"); };
    rig->onRigDisconnected += [](IRigController*) { say("disconnected"); };
    rig->onRigError += [](IRigController*, std::string const& e) { say("error " + e); };
    rig->onPttChange += [](IRigPttController*, bool on) { say(on ? "ptt on" : "ptt off"); };
    rig->onFreqModeChange += [](IRigFrequencyController*, uint64_t f, IRigFrequencyController::Mode m)
        { say("freq " + std::to_string(f) + " mode " + std::to_string((int)m)); };
    LinkAudioDevice in(rig, LinkAudioDevice::Input, 2), out(rig, LinkAudioDevice::Output, 2);
    in.setOnAudioData([](IAudioDevice&, void* d, size_t n, void* f) noexcept {
        int16_t* p = (int16_t*)d;
        for (size_t i = 0; i < n; ++i) fwrite(p + 2 * i, 2, 1, (FILE*)f);
    }, rx);
    out.setOnAudioData([](IAudioDevice& dev, void* d, size_t n, void*) noexcept {
        static double phase = 0;
        int16_t* p = (int16_t*)d;
        for (size_t i = 0; i < n; ++i) {
            int16_t v = tone ? (int16_t)(16000 * std::sin(phase)) : (int16_t)0;
            phase += 2 * 3.14159265358979 * 1500 / dev.getSampleRate();
            p[2 * i] = p[2 * i + 1] = v;
        }
    }, nullptr);
    rig->connect(); in.start(); out.start();
    std::string c;
    while (std::cin >> c && c != "quit") {
        if (c == "tx") { rig->ptt(true); tone = true; }
        if (c == "rx") {                     // as togglePTT(): stop, wait the latency, unkey
            tone = false;
            std::this_thread::sleep_for(std::chrono::microseconds(out.getLatencyInMicroseconds()));
            rig->ptt(false);
        }
        if (c == "freq") { uint64_t f; std::cin >> f; rig->setFrequency(f); rig->setMode(IRigFrequencyController::DIGU); }
    }
    in.stop(); out.stop(); rig->disconnect(); fclose(rx);
    say("done");
}
