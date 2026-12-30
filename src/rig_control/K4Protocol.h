//=========================================================================
// Name:            K4Protocol.h
// Purpose:         Elecraft "K4 Remote" wire protocol: framing, CAT/audio
//                  packets, SHA-384 password auth, RF-power commands, and an
//                  incremental parser. Dependency-free (std only) C++ port of
//                  WSJT-Z's K4RemoteProtocol (from K4-WSJTX by worldwidedx,
//                  GPL-3.0-or-later).
//=========================================================================
#ifndef K4_PROTOCOL_H
#define K4_PROTOCOL_H

#include <string>
#include <vector>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace K4Protocol {

typedef std::vector<uint8_t> Bytes;

enum PayloadType : uint8_t { CAT = 0x00, Audio = 0x01, Pan = 0x02, MiniPan = 0x03 };

static const uint16_t DEFAULT_PORT = 9205;   // plain (SHA-384 password)
static const uint16_t TLS_PORT     = 9204;   // TLS 1.2 PSK
static const size_t   MAX_BUFFER   = 1024 * 1024;
static const int      AUDIO_HEADER = 7;

// start = FE FD FC FB ; end = FB FC FD FE
const Bytes& startMarker();
const Bytes& endMarker();

Bytes build_packet(const Bytes& payload);
Bytes build_cat_packet(const std::string& command);
std::string build_authentication(const std::string& password);   // 96-char lowercase hex
Bytes build_audio_packet(const Bytes& audio, uint8_t sequence,
                         uint8_t encode_mode, uint16_t frame_samples);
std::string build_rf_power_command(double watts);
bool parse_rf_power(const std::string& command, double* value, bool* milliwatts = nullptr);

} // namespace K4Protocol

// Incremental parser: feed bytes, get whole payloads back via callbacks.
class K4Parser
{
public:
    std::function<void(uint8_t type, const uint8_t* payload, size_t n)> onPacket;
    std::function<void(const std::string& cat)> onCat;
    std::function<void(const uint8_t* payload, size_t n)> onAudio;
    std::function<void(const std::string& err)> onError;

    void parse(const uint8_t* data, size_t n);
    void clear() { buf_.clear(); }

private:
    void process_(const uint8_t* payload, size_t n);
    std::vector<uint8_t> buf_;
};

#endif // K4_PROTOCOL_H
