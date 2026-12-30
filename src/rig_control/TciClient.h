//=========================================================================
// Name:            TciClient.h
// Purpose:         Minimal RFC6455 WebSocket client for the TCI protocol.
//
// A dependency-free (std + BSD/Winsock sockets) WebSocket client that carries
// Expert Electronics' TCI: control as text messages ("vfo:0,0,14074000;") and
// audio as binary messages. It connects to a TCI server (the K4's own, or
// k3panel / FT-991a-Companion's tcibridge), and reconnects on its own.
//
// License: LGPL-2.1-or-later, to match freedv-gui.
//=========================================================================
#ifndef TCI_CLIENT_H
#define TCI_CLIENT_H

#include <string>
#include <vector>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <thread>
#include <atomic>
#include <mutex>

class TciClient
{
public:
    typedef std::function<void(const std::string&)> TextFn;
    typedef std::function<void(const uint8_t*, size_t)> BinaryFn;
    typedef std::function<void(bool)> StateFn;
    typedef std::function<void(const std::string&)> LogFn;

    TciClient();
    ~TciClient();

    void setOnText(TextFn fn)     { onText_ = std::move(fn); }
    void setOnBinary(BinaryFn fn) { onBinary_ = std::move(fn); }
    void setOnState(StateFn fn)   { onState_ = std::move(fn); }
    void setLog(LogFn fn)         { log_ = std::move(fn); }

    // Connect to host:port and keep reconnecting until stop(). Safe to call once.
    void start(const std::string& host, int port);
    void stop();

    bool connected() const { return connected_.load(); }

    // Thread-safe. Both return false if not currently connected.
    bool sendText(const std::string& text);
    bool sendBinary(const uint8_t* data, size_t n);

private:
    void run_();                 // connect + read loop, reconnects
    bool connectOnce_();         // TCP connect + WebSocket handshake
    bool handshake_();
    void readLoop_();            // parse frames until the socket drops
    bool dispatchFrames_(std::vector<uint8_t>& buf);
    bool sendFrame_(uint8_t opcode, const uint8_t* data, size_t n);
    bool sendAllLocked_(const uint8_t* data, size_t n);  // call with sendMutex_ held
    void closeSock_();
    void setConnected_(bool c);
    void logMsg_(const std::string& s);

    std::string host_;
    int port_;
    std::atomic<bool> running_;
    std::atomic<bool> connected_;
    int sock_;
    std::thread thread_;
    std::mutex sendMutex_;        // serializes writes to the socket
    std::mutex sockMutex_;        // guards sock_ across close vs send

    // Reassembly of a (possibly fragmented) message.
    std::vector<uint8_t> msg_;
    int msgOpcode_;
    std::vector<uint8_t> msg_pre_;   // bytes read past the handshake headers

    TextFn onText_;
    BinaryFn onBinary_;
    StateFn onState_;
    LogFn log_;
};

#endif // TCI_CLIENT_H
