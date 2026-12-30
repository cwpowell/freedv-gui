//=========================================================================
// Name:            K4AudioCodec.cpp
// License:         GPL-3.0-or-later (ported from K4-WSJTX by worldwidedx).
//=========================================================================
#include "K4AudioCodec.h"

#include <cmath>
#include <cstring>
#include <algorithm>

#if defined(_WIN32)
  #include <windows.h>
  static void* dl_open(const char* n) { return (void*)LoadLibraryA(n); }
  static void* dl_sym(void* h, const char* s) { return (void*)GetProcAddress((HMODULE)h, s); }
  static void  dl_close(void* h) { if (h) FreeLibrary((HMODULE)h); }
  static const char* OPUS_NAMES[] = { "libopus-0.dll", "opus.dll", nullptr };
#else
  #include <dlfcn.h>
  static void* dl_open(const char* n) { return dlopen(n, RTLD_NOW | RTLD_LOCAL); }
  static void* dl_sym(void* h, const char* s) { return dlsym(h, s); }
  static void  dl_close(void* h) { if (h) dlclose(h); }
  #if defined(__APPLE__)
    static const char* OPUS_NAMES[] = { "libopus.0.dylib", "@executable_path/../libs/libopus.0.dylib",
        "/opt/local/lib/libopus.0.dylib", "/opt/homebrew/lib/libopus.0.dylib", "/usr/local/lib/libopus.0.dylib", nullptr };
  #else
    static const char* OPUS_NAMES[] = { "libopus.so.0", "libopus.so", nullptr };
  #endif
#endif

namespace {

// Opus constants (from opus_defines.h) we need without the headers.
const int OPUS_APPLICATION_VOIP   = 2048;
const int OPUS_SET_BITRATE_REQUEST = 4002;
const int OPUS_RESET_STATE        = 4028;
const int MAX_FRAME_SAMPLES       = 1440;
const int MAX_OPUS_PACKET         = 4000;

inline int16_t clamp_sample(double v)
{
    double r = std::round(v);
    if (r < -32768.0) r = -32768.0;
    if (r >  32767.0) r =  32767.0;
    return (int16_t)r;
}

inline int32_t le_i32(const uint8_t* p)
{
    return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}
inline int16_t le_i16(const uint8_t* p)
{
    return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
inline void put_le16(uint8_t* p, int16_t v) { p[0] = (uint8_t)(v & 0xff); p[1] = (uint8_t)((v >> 8) & 0xff); }
inline void put_le32(uint8_t* p, uint32_t v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24); }

} // namespace

K4AudioCodec::K4AudioCodec() { loadOpus_(); }
K4AudioCodec::~K4AudioCodec() { unload_(); }

void K4AudioCodec::loadOpus_()
{
    for (int i = 0; OPUS_NAMES[i]; ++i)
    {
        lib_ = dl_open(OPUS_NAMES[i]);
        if (lib_) break;
    }
    if (!lib_)
    {
        error_ = "Opus runtime not found (EM2/EM3 audio unavailable; EM0/EM1 still work).";
        return;
    }
    enc_create_t enc_create = (enc_create_t)dl_sym(lib_, "opus_encoder_create");
    enc_destroy_             = (enc_destroy_t)dl_sym(lib_, "opus_encoder_destroy");
    encode_                  = (encode_t)dl_sym(lib_, "opus_encode");
    enc_ctl_                 = (enc_ctl_t)dl_sym(lib_, "opus_encoder_ctl");
    dec_create_t dec_create  = (dec_create_t)dl_sym(lib_, "opus_decoder_create");
    dec_destroy_             = (dec_destroy_t)dl_sym(lib_, "opus_decoder_destroy");
    decode_                  = (decode_t)dl_sym(lib_, "opus_decode");
    decode_float_            = (decode_float_t)dl_sym(lib_, "opus_decode_float");
    dec_ctl_                 = (dec_ctl_t)dl_sym(lib_, "opus_decoder_ctl");
    if (!enc_create || !enc_destroy_ || !encode_ || !enc_ctl_ ||
        !dec_create || !dec_destroy_ || !decode_ || !decode_float_ || !dec_ctl_)
    {
        error_ = "Opus library is missing required symbols.";
        unload_();
        return;
    }
    int st = 0;
    encoder_ = enc_create(12000, 1, OPUS_APPLICATION_VOIP, &st);
    if (!encoder_ || st != 0) { error_ = "Opus encoder init failed."; unload_(); return; }
    enc_ctl_(encoder_, OPUS_SET_BITRATE_REQUEST, (int32_t)24000);
    decoder_ = dec_create(12000, 2, &st);
    if (!decoder_ || st != 0) { error_ = "Opus decoder init failed."; unload_(); return; }
    monitor_ = dec_create(12000, 1, &st);
    if (!monitor_ || st != 0) { error_ = "Opus monitor init failed."; unload_(); return; }
}

void K4AudioCodec::unload_()
{
    if (monitor_ && dec_destroy_) dec_destroy_(monitor_);
    if (decoder_ && dec_destroy_) dec_destroy_(decoder_);
    if (encoder_ && enc_destroy_) enc_destroy_(encoder_);
    monitor_ = decoder_ = encoder_ = nullptr;
    if (lib_) { dl_close(lib_); lib_ = nullptr; }
}

bool K4AudioCodec::reset()
{
    return available() && enc_ctl_(encoder_, OPUS_RESET_STATE) == 0 &&
           dec_ctl_(decoder_, OPUS_RESET_STATE) == 0 &&
           dec_ctl_(monitor_, OPUS_RESET_STATE) == 0;
}

std::vector<int16_t> K4AudioCodec::decode(const uint8_t* payload, size_t n)
{
    // Offsets: type=0, version=1, sequence=2, mode=3, frame_size=4(LE16), srate=6, data=7
    const int HEADER = 7;
    if (!payload || (int)n <= HEADER || payload[0] != 0x01 /*Audio*/)
        return {};
    uint8_t mode = payload[3];
    int frame_samples = (int)((uint16_t)(payload[4] | (payload[5] << 8)));
    const uint8_t* data = payload + HEADER;
    int dlen = (int)n - HEADER;
    if (frame_samples <= 0 || frame_samples > MAX_FRAME_SAMPLES) return {};

    std::vector<int16_t> out;
    if (mode == 0)                               // EM0: stereo i32 container, /4
    {
        if (dlen < frame_samples * 2 * (int)sizeof(int32_t)) return {};
        out.resize(frame_samples);
        for (int i = 0; i < frame_samples; ++i)
            out[i] = clamp_sample(le_i32(data + i * 8) / 4.0);
    }
    else if (mode == 1)                          // EM1: stereo i16, x16
    {
        if (dlen < frame_samples * 2 * (int)sizeof(int16_t)) return {};
        out.resize(frame_samples);
        for (int i = 0; i < frame_samples; ++i)
            out[i] = clamp_sample(le_i16(data + i * 4) * 16.0);
    }
    else if (mode == 2)                          // EM2: Opus int, left x32
    {
        if (!available()) return {};
        std::vector<int16_t> stereo(MAX_FRAME_SAMPLES * 2);
        int count = decode_(decoder_, data, dlen, stereo.data(), MAX_FRAME_SAMPLES, 0);
        if (count <= 0 || count > MAX_FRAME_SAMPLES) return {};
        out.resize(count);
        for (int i = 0; i < count; ++i) out[i] = clamp_sample(stereo[i * 2] * 32.0);
    }
    else if (mode == 3)                          // EM3: Opus float, left x32 x32768
    {
        if (!available()) return {};
        std::vector<float> stereo(MAX_FRAME_SAMPLES * 2);
        int count = decode_float_(decoder_, data, dlen, stereo.data(), MAX_FRAME_SAMPLES, 0);
        if (count <= 0 || count > MAX_FRAME_SAMPLES) return {};
        out.resize(count);
        for (int i = 0; i < count; ++i) out[i] = clamp_sample(stereo[i * 2] * 32.0 * 32768.0);
    }
    return out;
}

std::vector<uint8_t> K4AudioCodec::encode(const int16_t* mono, size_t n, int encode_mode)
{
    if (!mono || n == 0) return {};
    if (encode_mode == 0)                        // EM0 TX: stereo float32 container
    {
        std::vector<uint8_t> out(n * 2 * sizeof(float));
        for (size_t i = 0; i < n; ++i)
        {
            float s = mono[i] / 32768.0f;
            uint32_t bits; std::memcpy(&bits, &s, 4);
            put_le32(out.data() + i * 8, bits);
            put_le32(out.data() + i * 8 + 4, bits);
        }
        return out;
    }
    if (encode_mode == 1)                        // EM1 TX: stereo i16
    {
        std::vector<uint8_t> out(n * 2 * sizeof(int16_t));
        for (size_t i = 0; i < n; ++i)
        {
            put_le16(out.data() + i * 4, mono[i]);
            put_le16(out.data() + i * 4 + 2, mono[i]);
        }
        return out;
    }
    if ((encode_mode == 2 || encode_mode == 3) && available())
    {
        std::vector<uint8_t> out(MAX_OPUS_PACKET);
        int32_t size = encode_(encoder_, mono, (int)n, out.data(), MAX_OPUS_PACKET);
        if (size <= 0) return {};
        out.resize(size);
        // Monitor: decode our own packet and keep 3 dB headroom (QK4 rule).
        std::vector<float> mon(n);
        int decoded = decode_float_(monitor_, out.data(), (int32_t)out.size(), mon.data(), (int)n, 0);
        if (decoded != (int)n) return {};
        for (float s : mon)
            if (!std::isfinite(s) || std::fabs(s) > 0.70710678f) return {};
        return out;
    }
    return {};
}
