//=========================================================================
// Name:            K4Transport.h
// Purpose:         TCP transport for the Elecraft "K4 Remote" protocol (plain,
//                  port 9205). Connects, sends the SHA-384 password auth, then
//                  streams framed CAT + audio through K4Parser. Dependency-free
//                  (std + sockets). On 9204 the same runs over TLS (K4Tls), the
//                  password being the key, so no digest is sent.
// License:         GPL-3.0-or-later (pairs with the K4Protocol port).
//=========================================================================
#ifndef K4_TRANSPORT_H
#define K4_TRANSPORT_H

#include "K4Protocol.h"
#include "K4Tls.h"

struct addrinfo;

#include <string>
#include <thread>
#include <atomic>
#include <mutex>
#include <functional>

class K4Transport
{
public:
    typedef std::function<void(const std::string&)> CatFn;
    typedef std::function<void(const uint8_t*, size_t)> AudioFn;
    typedef std::function<void(bool)> StateFn;
    typedef std::function<void(const std::string&)> LogFn;

    K4Transport();
    ~K4Transport();

    void setOnCat(CatFn fn)     { onCat_ = std::move(fn); }
    void setOnAudio(AudioFn fn) { onAudio_ = std::move(fn); }
    void setOnState(StateFn fn) { onState_ = std::move(fn); }
    void setLog(LogFn fn)       { log_ = std::move(fn); }

    // Connect to host:port and keep reconnecting until stop(). The password is
    // hashed (SHA-384) and sent as the K4's plain authentication. The K4 says
    // nothing about a wrong one, and just closes the connection: the first
    // packet from it is what shows that it accepted, and sets connected().
    void start(const std::string& host, int port, const std::string& password, bool encrypt = false);
    void stop();

    bool connected() const { return connected_.load(); }

    bool sendCat(const std::string& command);                 // wraps in a CAT packet
    bool sendAudioPacket(const K4Protocol::Bytes& packet);     // prebuilt audio packet

private:
    void run_();
    bool connectOnce_();
    void readLoop_();
    bool sendAllLocked_(const uint8_t* data, size_t n);
    void shutdownSock_();                    // ends the connection, from any thread
    void closeSock_();                       // and lets go of it: only from run_()
    int connectTo_(const struct addrinfo* address, std::string& error);
    void setConnected_(bool c);
    void logMsg_(const std::string& s) { if (log_) log_(s); }

    std::string host_, password_;
    int port_;
    bool encrypt_ = false;
    K4Tls tls_;
    std::atomic<bool> running_;
    std::atomic<bool> connected_;
    int sock_;
    std::thread thread_;
    std::mutex sendMutex_;
    std::mutex sockMutex_;
    K4Parser parser_;

    CatFn onCat_;
    AudioFn onAudio_;
    StateFn onState_;
    LogFn log_;
};

#endif // K4_TRANSPORT_H
