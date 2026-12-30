//=========================================================================
// Name:            K4AudioCodec.h
// Purpose:         Decode/encode Elecraft "K4 Remote" audio payloads.
//                  Receive -> 12 kHz mono S16 (main receiver). Transmit <- 12 kHz
//                  mono S16, per EM mode. EM0/EM1 are uncompressed; EM2/EM3 use
//                  Opus, loaded at RUNTIME (dlopen/LoadLibrary) so FreeDV needs
//                  no Opus build dependency. Dependency-free std C++ port of
//                  WSJT-Z's K4RemoteAudioCodec (from K4-WSJTX, GPL-3.0-or-later).
//=========================================================================
#ifndef K4_AUDIO_CODEC_H
#define K4_AUDIO_CODEC_H

#include <string>
#include <vector>
#include <cstddef>
#include <cstdint>

class K4AudioCodec
{
public:
    K4AudioCodec();
    ~K4AudioCodec();
    K4AudioCodec(const K4AudioCodec&) = delete;
    K4AudioCodec& operator=(const K4AudioCodec&) = delete;

    bool available() const { return encoder_ && decoder_ && monitor_; }
    std::string error() const { return error_; }
    bool reset();

    // Decode a whole K4 audio payload (from the type byte) to 12 kHz mono S16.
    // Empty on a malformed packet, an unsupported mode, or Opus being absent.
    std::vector<int16_t> decode(const uint8_t* payload, size_t n);

    // Encode a 12 kHz mono S16 frame to the K4 audio DATA bytes for a mode.
    // (Wrap the result with K4Protocol::build_audio_packet.)
    std::vector<uint8_t> encode(const int16_t* mono, size_t n, int encode_mode);

private:
    void loadOpus_();
    void unload_();

    void* lib_ = nullptr;         // opus shared-library handle
    void* encoder_ = nullptr;     // OpusEncoder* (12 kHz, 1 ch)
    void* decoder_ = nullptr;     // OpusDecoder* (12 kHz, 2 ch)
    void* monitor_ = nullptr;     // OpusDecoder* (12 kHz, 1 ch) for TX headroom check
    std::string error_;

    // Opus C ABI function pointers (resolved at runtime).
    typedef void* (*enc_create_t)(int32_t, int, int, int*);
    typedef void  (*enc_destroy_t)(void*);
    typedef int32_t (*encode_t)(void*, const int16_t*, int, unsigned char*, int32_t);
    typedef int   (*enc_ctl_t)(void*, int, ...);
    typedef void* (*dec_create_t)(int32_t, int, int*);
    typedef void  (*dec_destroy_t)(void*);
    typedef int   (*decode_t)(void*, const unsigned char*, int32_t, int16_t*, int, int);
    typedef int   (*decode_float_t)(void*, const unsigned char*, int32_t, float*, int, int);
    typedef int   (*dec_ctl_t)(void*, int, ...);

    enc_destroy_t  enc_destroy_ = nullptr;
    encode_t       encode_ = nullptr;
    enc_ctl_t      enc_ctl_ = nullptr;
    dec_destroy_t  dec_destroy_ = nullptr;
    decode_t       decode_ = nullptr;
    decode_float_t decode_float_ = nullptr;
    dec_ctl_t      dec_ctl_ = nullptr;
};

#endif // K4_AUDIO_CODEC_H
