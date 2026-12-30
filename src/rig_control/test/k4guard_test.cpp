// Validates K4TxGuard against WSJT-Z's two guard vectors.
// Build: g++ -std=c++14 K4TxGuard.cpp k4guard_test.cpp -o k4guard_test
#include "K4TxGuard.h"
#include <cstdio>
#include <cmath>
#include <memory>
#include <string>
#include <algorithm>

static int failures = 0;
#define CHECK(cond, what) do { if (cond) printf("PASS  %s\n", what); \
    else { printf("FAIL  %s\n", what); ++failures; } } while(0)

static std::string tm(int alc)
{
    char b[16]; std::snprintf(b, sizeof(b), "TM%03d000000000", alc); return b;
}

int main()
{
    // 1. Calibration settles at the low edge of ALC 5 across meter shapes.
    bool allCal = true;
    for (double edge : {-52., -39.1, -33., -30.2, -20., -12.})
    {
        auto control = std::make_shared<K4TxControl>();
        K4TxGuard guard(control);
        guard.begin(1, 0, true);
        auto drive = [&]{ return 20.0 * std::log10(control->gain.load()); };
        auto alc = [&]{ return std::max(0, std::min(9, 5 + (int)std::floor((drive() - edge) / 7.0))); };
        K4TxGuard::Action action = K4TxGuard::Action::None;
        for (int64_t now = 0; now < 30000; now += 250)
        {
            guard.audio_accepted(now);
            action = guard.meter(tm(alc()), now);
            if (action == K4TxGuard::Action::Calibrated || action == K4TxGuard::Action::Tripped)
                break;
        }
        bool ok = action == K4TxGuard::Action::Calibrated && alc() == 5 && (drive() - edge) <= 1.05;
        if (!ok) { printf("   (edge %.1f: action=%d alc=%d drive-edge=%.2f)\n",
                          edge, (int)action, alc(), drive() - edge); allCal = false; }
    }
    CHECK(allCal, "calibration settles at low edge of ALC 5 (all meter shapes)");

    // 2. Emergency ALC trips immediately and revokes the generation.
    {
        auto control = std::make_shared<K4TxControl>();
        K4TxGuard guard(control);
        guard.begin(7, 0);
        auto a = guard.meter("TM010000000000", 100);
        CHECK(a == K4TxGuard::Action::Tripped, "emergency ALC trips");
        CHECK(guard.latched(), "guard latches after trip");
        CHECK(!control->allows(7), "trip revokes the TX generation");
    }

    // 3. An over outlasts a pause in the ALC readings, but not their loss, and
    // calibration outlasts neither.
    for (bool calibration : {false, true})
    {
        auto control = std::make_shared<K4TxControl>();
        K4TxGuard guard(control);
        guard.begin(1, 0, calibration);
        int64_t now = 0, stopped = -1;
        for (; now <= 1000; now += 250) { guard.audio_accepted(now); guard.meter(tm(3), now); }
        for (; now < 10000 && stopped < 0; now += 250)
        {
            guard.audio_accepted(now);
            if (guard.tick(now) == K4TxGuard::Action::Tripped) stopped = now - 1000;
        }
        CHECK(stopped == (calibration ? 1500 : 5000),
              calibration ? "calibration stops 1.5 s after the last reading" : "an over stops 5 s after the last reading");
    }

    printf("\n%s (%d failure%s)\n", failures?"FAILURES":"ALL PASS", failures, failures==1?"":"s");
    return failures ? 1 : 0;
}
