// Validates K4Protocol against WSJT-Z's tst_k4remote.cpp vectors.
// Build: g++ -std=c++14 K4Protocol.cpp k4proto_test.cpp -o k4proto_test
#include "K4Protocol.h"
#include <cstdio>
#include <string>
#include <vector>

static int failures = 0;
#define CHECK(cond, what) do { if (cond) printf("PASS  %s\n", what); \
    else { printf("FAIL  %s\n", what); ++failures; } } while(0)

static std::string hexOf(const K4Protocol::Bytes& b, size_t off, size_t n)
{
    static const char* H = "0123456789abcdef";
    std::string s;
    for (size_t i = off; i < off + n && i < b.size(); ++i)
    { s.push_back(H[b[i] >> 4]); s.push_back(H[b[i] & 0xf]); }
    return s;
}

int main()
{
    using namespace K4Protocol;

    // 1. SHA-384 password auth
    std::string auth = build_authentication("K4 password");
    CHECK(auth.size() == 96, "auth is 96 hex chars");
    CHECK(auth == "cc4c712fecbe6307e9370a95c12807a3f22c9511f868b21efd56635ea8d0"
                  "84f1ac63ba99745ddd801b791383c2e83156", "auth matches SHA-384 vector");

    // 2. CAT framing round-trip, fragmented one byte at a time
    {
        K4Parser p;
        std::vector<std::string> got;
        p.onCat = [&](const std::string& c){ got.push_back(c); };
        Bytes frame = build_cat_packet("FA00014074000;");
        for (uint8_t byte : frame) p.parse(&byte, 1);
        CHECK(got.size() == 1 && got[0] == "FA00014074000;", "CAT survives fragmentation");
    }
    // 2b. Coalesced
    {
        K4Parser p;
        std::vector<std::string> got;
        p.onCat = [&](const std::string& c){ got.push_back(c); };
        Bytes a = build_cat_packet("MD6;"), b = build_cat_packet("DT0;");
        Bytes both = a; both.insert(both.end(), b.begin(), b.end());
        p.parse(both.data(), both.size());
        CHECK(got.size() == 2 && got[0] == "MD6;" && got[1] == "DT0;", "CAT survives coalescing");
    }

    // 3. Audio packet wire header
    {
        Bytes audio{0x12, 0x34, 0x56};
        Bytes frame = build_audio_packet(audio, 0xa5, 3, 720);
        CHECK(hexOf(frame, 0, 4) == "fefdfcfb", "audio start marker");
        CHECK(hexOf(frame, frame.size()-4, 4) == "fbfcfdfe", "audio end marker");
        uint32_t len = (frame[4]<<24)|(frame[5]<<16)|(frame[6]<<8)|frame[7];
        CHECK(len == 10, "audio payload length = 10");
        const uint8_t* pl = frame.data() + 8;
        CHECK(pl[0]==Audio && pl[1]==1 && pl[2]==0xa5 && pl[3]==3, "audio header type/ver/seq/mode");
        uint16_t fs = pl[4] | (pl[5]<<8);
        CHECK(fs == 720 && pl[6]==0, "audio frame_samples LE + samplerate code");
    }

    // 4. RF power commands + readback
    CHECK(build_rf_power_command(0.1)  == "PC001L;PC;", "rf power 0.1");
    CHECK(build_rf_power_command(9.9)  == "PC099L;PC;", "rf power 9.9");
    CHECK(build_rf_power_command(10.)  == "PC100L;PC;", "rf power 10.0");
    CHECK(build_rf_power_command(10.1) == "PC011H;PC;", "rf power 10.1");
    CHECK(build_rf_power_command(110.) == "PC110H;PC;", "rf power 110");
    {
        double v = 0; bool mw = false;
        CHECK(parse_rf_power("PC099L", &v, &mw) && v == 9.9 && !mw, "readback PC099L");
        CHECK(parse_rf_power("PC075H", &v, &mw) && v == 75. && !mw, "readback PC075H");
        CHECK(parse_rf_power("PC010X", &v, &mw) && v == 1.  && mw,  "readback PC010X");
        CHECK(!parse_rf_power("PC;", &v, &mw), "readback PC; rejected");
    }

    printf("\n%s (%d failure%s)\n", failures ? "FAILURES" : "ALL PASS",
           failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
