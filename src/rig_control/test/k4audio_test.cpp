// Validates K4AudioCodec against WSJT-Z's tst_k4remote audio vectors + Opus round-trip.
// Build: g++ -std=c++14 K4AudioCodec.cpp k4audio_test.cpp -o k4audio_test -ldl
#include "K4AudioCodec.h"
#include <cstdio>
#include <cstring>
#include <vector>
#include <cstdint>

static int failures = 0;
#define CHECK(cond, what) do { if (cond) printf("PASS  %s\n", what); \
    else { printf("FAIL  %s\n", what); ++failures; } } while(0)

static void put_le16(std::vector<uint8_t>& v, uint16_t x){ v.push_back(x&0xff); v.push_back((x>>8)&0xff); }
static void put_le32(std::vector<uint8_t>& v, uint32_t x){ for(int i=0;i<4;++i) v.push_back((x>>(8*i))&0xff); }

static std::vector<uint8_t> audio_header(uint8_t mode, uint16_t frames, uint8_t seq=0)
{
    std::vector<uint8_t> p;
    p.push_back(0x01); p.push_back(0x01); p.push_back(seq); p.push_back(mode);
    put_le16(p, frames); p.push_back(0x00);     // 7-byte header
    return p;
}

int main()
{
    K4AudioCodec codec;
    printf("Opus available: %s  (%s)\n", codec.available() ? "yes" : "no", codec.error().c_str());

    // EM0 receive: stereo i32 [4000,32000,-4000,-32000], 2 frames -> left/4 = [1000,-1000]
    {
        auto p = audio_header(0, 2);
        put_le32(p, (uint32_t)4000); put_le32(p, (uint32_t)32000);
        put_le32(p, (uint32_t)(int32_t)-4000); put_le32(p, (uint32_t)(int32_t)-32000);
        auto d = codec.decode(p.data(), p.size());
        CHECK(d.size()==2 && d[0]==1000 && d[1]==-1000, "EM0 decode selects main rx, /4");
    }
    // EM1 receive: stereo i16 [100,2000,-100,-2000] -> left*16 = [1600,-1600]
    {
        auto p = audio_header(1, 2);
        int16_t s[4]={100,2000,-100,-2000};
        for (int i=0;i<4;++i) put_le16(p, (uint16_t)s[i]);
        auto d = codec.decode(p.data(), p.size());
        CHECK(d.size()==2 && d[0]==1600 && d[1]==-1600, "EM1 decode selects main rx, x16");
    }
    // EM1 transmit: mono {123,-456} -> stereo [123,123,-456,-456]
    {
        int16_t mono[2]={123,-456};
        auto e = codec.encode(mono, 2, 1);
        bool ok = e.size()==8;
        if (ok) { int16_t* s=(int16_t*)e.data(); ok = s[0]==123&&s[1]==123&&s[2]==-456&&s[3]==-456; }
        CHECK(ok, "EM1 encode is stereo duplicate");
    }
    // Opus EM3 round-trip (only if the runtime loaded)
    if (codec.available())
    {
        const int N = 480;
        std::vector<int16_t> mono(N);
        for (int i=0;i<N;++i) mono[i] = (int16_t)((i%200)*40 - 4000);
        auto enc = codec.encode(mono.data(), N, 3);
        CHECK(!enc.empty(), "EM3 encode (protected monitor) non-empty");
        if (!enc.empty())
        {
            auto p = audio_header(3, N, 7);
            p.insert(p.end(), enc.begin(), enc.end());
            auto d = codec.decode(p.data(), p.size());
            CHECK((int)d.size()==N, "EM3 decode yields N mono samples");
        }
        // EM2 too
        auto enc2 = codec.encode(mono.data(), N, 2);
        CHECK(!enc2.empty(), "EM2 encode non-empty");
        if (!enc2.empty())
        {
            auto p = audio_header(2, N, 1);
            p.insert(p.end(), enc2.begin(), enc2.end());
            CHECK((int)codec.decode(p.data(), p.size()).size()==N, "EM2 decode yields N mono samples");
        }
    }
    else
        printf("(skipping Opus EM2/EM3 round-trip: no Opus runtime here)\n");

    printf("\n%s (%d failure%s)\n", failures?"FAILURES":"ALL PASS", failures, failures==1?"":"s");
    return failures?1:0;
}
