//=========================================================================
// Name:            K4Protocol.cpp
// Purpose:         Elecraft "K4 Remote" wire protocol (see K4Protocol.h).
// License:         GPL-3.0-or-later (ported from K4-WSJTX by worldwidedx).
//=========================================================================
#include "K4Protocol.h"

#include <cstdlib>
#include <cmath>
#include <cstring>
#include <algorithm>

// ----------------------------------------------------------------------------
// SHA-384 (SHA-512 core, SHA-384 init vector, truncated to 48 bytes). Bundled
// so the plain (port 9205) path needs no OpenSSL.
// ----------------------------------------------------------------------------
namespace {

inline uint64_t ror64(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }

const uint64_t K512[80] = {
    0x428a2f98d728ae22ULL,0x7137449123ef65cdULL,0xb5c0fbcfec4d3b2fULL,0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL,0x59f111f1b605d019ULL,0x923f82a4af194f9bULL,0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL,0x12835b0145706fbeULL,0x243185be4ee4b28cULL,0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL,0x80deb1fe3b1696b1ULL,0x9bdc06a725c71235ULL,0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL,0xefbe4786384f25e3ULL,0x0fc19dc68b8cd5b5ULL,0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL,0x4a7484aa6ea6e483ULL,0x5cb0a9dcbd41fbd4ULL,0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL,0xa831c66d2db43210ULL,0xb00327c898fb213fULL,0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL,0xd5a79147930aa725ULL,0x06ca6351e003826fULL,0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL,0x2e1b21385c26c926ULL,0x4d2c6dfc5ac42aedULL,0x53380d139d95b3dfULL,
    0x650a73548baf63deULL,0x766a0abb3c77b2a8ULL,0x81c2c92e47edaee6ULL,0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL,0xa81a664bbc423001ULL,0xc24b8b70d0f89791ULL,0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL,0xd69906245565a910ULL,0xf40e35855771202aULL,0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL,0x1e376c085141ab53ULL,0x2748774cdf8eeb99ULL,0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL,0x4ed8aa4ae3418acbULL,0x5b9cca4f7763e373ULL,0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL,0x78a5636f43172f60ULL,0x84c87814a1f0ab72ULL,0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL,0xa4506cebde82bde9ULL,0xbef9a3f7b2c67915ULL,0xc67178f2e372532bULL,
    0xca273eceea26619cULL,0xd186b8c721c0c207ULL,0xeada7dd6cde0eb1eULL,0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL,0x0a637dc5a2c898a6ULL,0x113f9804bef90daeULL,0x1b710b35131c471bULL,
    0x28db77f523047d84ULL,0x32caab7b40c72493ULL,0x3c9ebe0a15c9bebcULL,0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL,0x597f299cfc657e2aULL,0x5fcb6fab3ad6faecULL,0x6c44198c4a475817ULL
};

std::string sha384_hex(const uint8_t* msg, size_t len)
{
    uint64_t H[8] = {
        0xcbbb9d5dc1059ed8ULL,0x629a292a367cd507ULL,0x9159015a3070dd17ULL,0x152fecd8f70e5939ULL,
        0x67332667ffc00b31ULL,0x8eb44a8768581511ULL,0xdb0c2e0d64f98fa7ULL,0x47b5481dbefa4fa4ULL
    };
    // Pad: message + 0x80 + zeros + 128-bit big-endian bit length.
    std::vector<uint8_t> data(msg, msg + len);
    uint64_t bitlen = (uint64_t)len * 8;
    data.push_back(0x80);
    while (data.size() % 128 != 112) data.push_back(0x00);
    for (int i = 0; i < 8; ++i) data.push_back(0x00);           // high 64 bits of length = 0
    for (int i = 7; i >= 0; --i) data.push_back((uint8_t)(bitlen >> (i * 8)));

    for (size_t off = 0; off < data.size(); off += 128)
    {
        uint64_t w[80];
        for (int i = 0; i < 16; ++i)
        {
            w[i] = 0;
            for (int j = 0; j < 8; ++j) w[i] = (w[i] << 8) | data[off + i * 8 + j];
        }
        for (int i = 16; i < 80; ++i)
        {
            uint64_t s0 = ror64(w[i-15], 1) ^ ror64(w[i-15], 8) ^ (w[i-15] >> 7);
            uint64_t s1 = ror64(w[i-2], 19) ^ ror64(w[i-2], 61) ^ (w[i-2] >> 6);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        uint64_t a=H[0],b=H[1],c=H[2],d=H[3],e=H[4],f=H[5],g=H[6],h=H[7];
        for (int i = 0; i < 80; ++i)
        {
            uint64_t S1 = ror64(e,14) ^ ror64(e,18) ^ ror64(e,41);
            uint64_t ch = (e & f) ^ (~e & g);
            uint64_t t1 = h + S1 + ch + K512[i] + w[i];
            uint64_t S0 = ror64(a,28) ^ ror64(a,34) ^ ror64(a,39);
            uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint64_t t2 = S0 + maj;
            h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        H[0]+=a; H[1]+=b; H[2]+=c; H[3]+=d; H[4]+=e; H[5]+=f; H[6]+=g; H[7]+=h;
    }
    // SHA-384 output = first 6 of the 8 state words (48 bytes), as lowercase hex.
    static const char* HEX = "0123456789abcdef";
    std::string out;
    out.reserve(96);
    for (int i = 0; i < 6; ++i)
        for (int j = 7; j >= 0; --j)
        {
            uint8_t byte = (uint8_t)(H[i] >> (j * 8));
            out.push_back(HEX[byte >> 4]);
            out.push_back(HEX[byte & 0xf]);
        }
    return out;
}

} // namespace

namespace K4Protocol {

const Bytes& startMarker() { static const Bytes m{0xFE,0xFD,0xFC,0xFB}; return m; }
const Bytes& endMarker()   { static const Bytes m{0xFB,0xFC,0xFD,0xFE}; return m; }

Bytes build_packet(const Bytes& payload)
{
    Bytes p;
    p.reserve(payload.size() + 12);
    const Bytes& s = startMarker();
    p.insert(p.end(), s.begin(), s.end());
    uint32_t n = (uint32_t)payload.size();
    p.push_back((n >> 24) & 0xff);
    p.push_back((n >> 16) & 0xff);
    p.push_back((n >> 8) & 0xff);
    p.push_back(n & 0xff);
    p.insert(p.end(), payload.begin(), payload.end());
    const Bytes& e = endMarker();
    p.insert(p.end(), e.begin(), e.end());
    return p;
}

Bytes build_cat_packet(const std::string& command)
{
    Bytes payload;
    payload.reserve(command.size() + 3);
    payload.push_back(CAT);
    payload.push_back(0x00);
    payload.push_back(0x00);
    payload.insert(payload.end(), command.begin(), command.end());
    return build_packet(payload);
}

std::string build_authentication(const std::string& password)
{
    return sha384_hex((const uint8_t*)password.data(), password.size());
}

Bytes build_audio_packet(const Bytes& audio, uint8_t sequence,
                         uint8_t encode_mode, uint16_t frame_samples)
{
    Bytes payload;
    payload.reserve(AUDIO_HEADER + audio.size());
    payload.push_back(Audio);
    payload.push_back(0x01);
    payload.push_back(sequence);
    payload.push_back(encode_mode);
    payload.push_back((uint8_t)(frame_samples & 0xff));
    payload.push_back((uint8_t)((frame_samples >> 8) & 0xff));
    payload.push_back(0x00);                        // 12 kHz sample-rate code
    payload.insert(payload.end(), audio.begin(), audio.end());
    return build_packet(payload);
}

std::string build_rf_power_command(double watts)
{
    if (!std::isfinite(watts)) watts = 0.1;
    char buf[32];
    if (watts <= 10.0)
    {
        int raw = (int)std::lround(watts * 10.0);
        raw = std::max(1, std::min(100, raw));
        std::snprintf(buf, sizeof(buf), "PC%03dL;PC;", raw);
    }
    else
    {
        int raw = (int)std::lround(watts);
        raw = std::max(11, std::min(110, raw));
        std::snprintf(buf, sizeof(buf), "PC%03dH;PC;", raw);
    }
    return std::string(buf);
}

bool parse_rf_power(const std::string& command, double* value, bool* milliwatts)
{
    if (!value || command.size() < 6 || command.compare(0, 2, "PC") != 0)
        return false;
    std::string digits = command.substr(2, 3);
    for (char c : digits) if (c < '0' || c > '9') return false;
    int raw = std::atoi(digits.c_str());
    char range = command[5];
    if (range >= 'a' && range <= 'z') range = (char)(range - 'a' + 'A');
    if (range == 'L') { *value = raw / 10.0; if (milliwatts) *milliwatts = false; return true; }
    if (range == 'H') { *value = raw;        if (milliwatts) *milliwatts = false; return true; }
    if (range == 'X') { *value = raw / 10.0; if (milliwatts) *milliwatts = true;  return true; }
    return false;
}

} // namespace K4Protocol

// ---------------------------------------------------------------------------
// Incremental parser
// ---------------------------------------------------------------------------
static long find_marker(const std::vector<uint8_t>& buf, const K4Protocol::Bytes& m, size_t from)
{
    if (buf.size() < m.size()) return -1;
    for (size_t i = from; i + m.size() <= buf.size(); ++i)
        if (std::equal(m.begin(), m.end(), buf.begin() + i)) return (long)i;
    return -1;
}

void K4Parser::parse(const uint8_t* data, size_t n)
{
    buf_.insert(buf_.end(), data, data + n);
    if (buf_.size() > K4Protocol::MAX_BUFFER)
    {
        buf_.clear();
        if (onError) onError("K4 remote protocol buffer exceeded its safety limit.");
        return;
    }
    const K4Protocol::Bytes& start = K4Protocol::startMarker();
    const K4Protocol::Bytes& end = K4Protocol::endMarker();
    for (;;)
    {
        long s = find_marker(buf_, start, 0);
        if (s < 0)
        {
            if (buf_.size() > 3) buf_.erase(buf_.begin(), buf_.end() - 3);
            return;
        }
        if (s > 0) buf_.erase(buf_.begin(), buf_.begin() + s);
        if (buf_.size() < 8) return;
        uint32_t len = (buf_[4] << 24) | (buf_[5] << 16) | (buf_[6] << 8) | buf_[7];
        if (len > K4Protocol::MAX_BUFFER)
        {
            buf_.erase(buf_.begin(), buf_.begin() + 4);
            if (onError) onError("K4 remote packet advertised an invalid length.");
            continue;
        }
        size_t total = 12 + (size_t)len;
        if (buf_.size() < total) return;
        if (!std::equal(end.begin(), end.end(), buf_.begin() + (total - 4)))
        {
            buf_.erase(buf_.begin(), buf_.begin() + 4);
            if (onError) onError("K4 remote packet had an invalid end marker.");
            continue;
        }
        process_(buf_.data() + 8, len);
        buf_.erase(buf_.begin(), buf_.begin() + total);
    }
}

void K4Parser::process_(const uint8_t* payload, size_t n)
{
    if (n == 0) return;
    uint8_t type = payload[0];
    if (onPacket) onPacket(type, payload, n);
    if (type == K4Protocol::CAT && n > 3)
    {
        if (onCat) onCat(std::string((const char*)payload + 3, n - 3));
    }
    else if (type == K4Protocol::Audio && n > (size_t)K4Protocol::AUDIO_HEADER)
    {
        if (onAudio) onAudio(payload, n);
    }
}
