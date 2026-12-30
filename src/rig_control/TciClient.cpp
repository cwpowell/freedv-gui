//=========================================================================
// Name:            TciClient.cpp
// Purpose:         Minimal RFC6455 WebSocket client for the TCI protocol.
// License:         LGPL-2.1-or-later, to match freedv-gui.
//=========================================================================
#include "TciClient.h"

#include <cstring>
#include <random>
#include <chrono>

#if defined(_WIN32)
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #define CLOSESOCK closesocket
  static bool wsaStarted = false;
  static void ensureWsa() { if (!wsaStarted) { WSADATA w; WSAStartup(MAKEWORD(2,2), &w); wsaStarted = true; } }
  static bool wouldBlock() { int e = WSAGetLastError(); return e == WSAETIMEDOUT || e == WSAEWOULDBLOCK || e == WSAEINTR; }
  static void setRecvTimeout(int s, int ms) { DWORD t = ms; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&t, sizeof(t)); }
#else
  #include <sys/socket.h>
  #include <sys/time.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <netdb.h>
  #include <unistd.h>
  #include <arpa/inet.h>
  #include <cerrno>
  #define CLOSESOCK ::close
  static void ensureWsa() {}
  static bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
  static void setRecvTimeout(int s, int ms) { struct timeval tv; tv.tv_sec = ms / 1000; tv.tv_usec = (ms % 1000) * 1000; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)); }
#endif

namespace {

std::string base64(const uint8_t* data, size_t n)
{
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((n + 2) / 3) * 4);
    for (size_t i = 0; i < n; i += 3)
    {
        uint32_t v = data[i] << 16;
        if (i + 1 < n) v |= data[i + 1] << 8;
        if (i + 2 < n) v |= data[i + 2];
        out.push_back(T[(v >> 18) & 0x3f]);
        out.push_back(T[(v >> 12) & 0x3f]);
        out.push_back(i + 1 < n ? T[(v >> 6) & 0x3f] : '=');
        out.push_back(i + 2 < n ? T[v & 0x3f] : '=');
    }
    return out;
}

uint32_t rand32()
{
    static thread_local std::mt19937 gen{std::random_device{}()};
    return gen();
}

} // namespace

TciClient::TciClient()
    : port_(0), running_(false), connected_(false), sock_(-1), msgOpcode_(0)
{
    ensureWsa();
}

TciClient::~TciClient()
{
    stop();
}

void TciClient::logMsg_(const std::string& s)
{
    if (log_) log_(s);
}

void TciClient::start(const std::string& host, int port)
{
    if (running_.exchange(true)) return;   // already started
    host_ = host;
    port_ = port;
    thread_ = std::thread(&TciClient::run_, this);
}

void TciClient::stop()
{
    if (!running_.exchange(false)) return;
    closeSock_();                          // break any blocking recv
    if (thread_.joinable()) thread_.join();
    setConnected_(false);
}

void TciClient::setConnected_(bool c)
{
    bool was = connected_.exchange(c);
    if (was != c && onState_) onState_(c);
}

void TciClient::closeSock_()
{
    std::lock_guard<std::mutex> lk(sockMutex_);
    if (sock_ >= 0)
    {
#if defined(_WIN32)
        shutdown(sock_, SD_BOTH);
#else
        shutdown(sock_, SHUT_RDWR);
#endif
        CLOSESOCK(sock_);
        sock_ = -1;
    }
}

void TciClient::run_()
{
    while (running_.load())
    {
        if (connectOnce_())
        {
            setConnected_(true);
            readLoop_();                   // blocks until the link drops
            setConnected_(false);
        }
        closeSock_();
        // Back off a moment before reconnecting, but wake promptly on stop().
        for (int i = 0; i < 10 && running_.load(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

bool TciClient::connectOnce_()
{
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    std::string portStr = std::to_string(port_);
    if (getaddrinfo(host_.c_str(), portStr.c_str(), &hints, &res) != 0 || !res)
    {
        logMsg_("TCI: cannot resolve " + host_);
        return false;
    }
    int s = -1;
    for (struct addrinfo* a = res; a; a = a->ai_next)
    {
        s = (int)socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s < 0) continue;
        if (connect(s, a->ai_addr, (int)a->ai_addrlen) == 0) break;
        CLOSESOCK(s);
        s = -1;
    }
    freeaddrinfo(res);
    if (s < 0)
    {
        logMsg_("TCI: cannot connect to " + host_ + ":" + portStr);
        return false;
    }
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
    setRecvTimeout(s, 200);        // so the read loop re-checks running_ ~5x/s
    {
        std::lock_guard<std::mutex> lk(sockMutex_);
        sock_ = s;
    }
    if (!handshake_())
    {
        logMsg_("TCI: WebSocket handshake failed");
        return false;
    }
    logMsg_("TCI: connected to " + host_ + ":" + portStr);
    return true;
}

bool TciClient::handshake_()
{
    uint8_t keyBytes[16];
    for (int i = 0; i < 16; i += 4)
    {
        uint32_t r = rand32();
        std::memcpy(keyBytes + i, &r, 4);
    }
    std::string key = base64(keyBytes, 16);
    std::string req =
        "GET / HTTP/1.1\r\n"
        "Host: " + host_ + ":" + std::to_string(port_) + "\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: " + key + "\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";
    {
        std::lock_guard<std::mutex> lk(sendMutex_);
        if (!sendAllLocked_((const uint8_t*)req.data(), req.size())) return false;
    }
    // Read the response headers (up to the blank line). recv() is done WITHOUT
    // holding sockMutex_ (only the fd fetch is locked) so stop()/closeSock_ can
    // break a blocked read by closing the socket.
    std::string resp;
    uint8_t buf[1024];
    auto t0 = std::chrono::steady_clock::now();
    while (resp.find("\r\n\r\n") == std::string::npos)
    {
        int s;
        { std::lock_guard<std::mutex> lk(sockMutex_); s = sock_; }
        if (s < 0) return false;
        int n = (int)recv(s, (char*)buf, sizeof(buf), 0);
        if (n > 0) { resp.append((const char*)buf, n); }
        else if (n == 0) return false;                 // peer closed
        else
        {
            // Timed out (200 ms recv timeout): keep waiting up to 5 s total.
            if (wouldBlock() && running_.load()
                && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5))
                continue;
            return false;
        }
        if (resp.size() > 16384) return false;
    }
    // Any leftover bytes after the headers belong to the first frame(s).
    size_t hdrEnd = resp.find("\r\n\r\n") + 4;
    if (hdrEnd < resp.size())
        msg_pre_.assign(resp.begin() + hdrEnd, resp.end());
    return resp.compare(0, 12, "HTTP/1.1 101") == 0
        || resp.find(" 101 ") != std::string::npos;
}

// recv() on an already-fetched fd, done OUTSIDE any lock. Returns >0 with data,
// 0 on a harmless recv timeout (so the caller can re-check running_), and <0
// when the socket has truly dropped.
int readSomeInto(int sock, std::vector<uint8_t>& out)
{
    if (sock < 0) return -1;
    uint8_t buf[65536];
    int n = (int)recv(sock, (char*)buf, sizeof(buf), 0);
    if (n > 0) { out.insert(out.end(), buf, buf + n); return n; }
    if (n == 0) return -1;                 // peer closed
    return wouldBlock() ? 0 : -1;          // timeout vs real error
}

void TciClient::readLoop_()
{
    std::vector<uint8_t> buf;
    if (!msg_pre_.empty()) { buf.swap(msg_pre_); msg_pre_.clear(); }
    msg_.clear();
    msgOpcode_ = 0;
    while (running_.load())
    {
        if (!dispatchFrames_(buf)) return;     // close frame or protocol error
        int s;
        { std::lock_guard<std::mutex> lk(sockMutex_); s = sock_; }
        if (s < 0) return;
        if (readSomeInto(s, buf) < 0) return;
    }
}

// Consume every complete frame currently in buf. Returns false to end the
// connection (close frame received, or a protocol error).
bool TciClient::dispatchFrames_(std::vector<uint8_t>& buf)
{
    size_t off = 0;
    while (true)
    {
        if (buf.size() - off < 2) break;
        uint8_t b0 = buf[off], b1 = buf[off + 1];
        bool fin = b0 & 0x80;
        uint8_t opcode = b0 & 0x0f;
        bool masked = b1 & 0x80;
        uint64_t len = b1 & 0x7f;
        size_t at = off + 2;
        if (len == 126)
        {
            if (buf.size() - off < 4) break;
            len = (buf[at] << 8) | buf[at + 1];
            at += 2;
        }
        else if (len == 127)
        {
            if (buf.size() - off < 10) break;
            len = 0;
            for (int i = 0; i < 8; ++i) len = (len << 8) | buf[at + i];
            at += 8;
        }
        if (len > (1u << 24)) return false;        // absurd; drop the link
        size_t maskAt = at;
        if (masked) at += 4;
        if (buf.size() < at + len) break;          // frame not all here yet
        const uint8_t* payload = buf.data() + at;
        std::vector<uint8_t> unmasked;
        if (masked && len)                         // servers normally don't mask
        {
            unmasked.resize(len);
            for (uint64_t i = 0; i < len; ++i)
                unmasked[i] = payload[i] ^ buf[maskAt + (i & 3)];
            payload = unmasked.data();
        }

        if (opcode == 0x8)                         // close
        {
            off = at + len;
            buf.erase(buf.begin(), buf.begin() + off);
            return false;
        }
        else if (opcode == 0x9)                    // ping -> pong
        {
            sendFrame_(0xA, payload, len);
        }
        else if (opcode == 0xA)                    // pong
        {
            // ignore
        }
        else
        {
            if (opcode != 0x0)                     // new message (text/binary)
            {
                msg_.clear();
                msgOpcode_ = opcode;
            }
            msg_.insert(msg_.end(), payload, payload + len);
            if (fin)
            {
                if (msgOpcode_ == 0x1 && onText_)
                    onText_(std::string((const char*)msg_.data(), msg_.size()));
                else if (msgOpcode_ == 0x2 && onBinary_)
                    onBinary_(msg_.data(), msg_.size());
                msg_.clear();
            }
        }
        off = at + len;
    }
    if (off) buf.erase(buf.begin(), buf.begin() + off);
    return true;
}

bool TciClient::sendFrame_(uint8_t opcode, const uint8_t* data, size_t n)
{
    // Client frames MUST be masked (RFC 6455).
    std::vector<uint8_t> frame;
    frame.reserve(n + 14);
    frame.push_back(0x80 | opcode);
    uint8_t maskBit = 0x80;
    if (n < 126)
        frame.push_back(maskBit | (uint8_t)n);
    else if (n < 65536)
    {
        frame.push_back(maskBit | 126);
        frame.push_back((n >> 8) & 0xff);
        frame.push_back(n & 0xff);
    }
    else
    {
        frame.push_back(maskBit | 127);
        for (int i = 7; i >= 0; --i) frame.push_back((uint8_t)((uint64_t)n >> (i * 8)));
    }
    uint8_t mask[4];
    uint32_t r = rand32();
    std::memcpy(mask, &r, 4);
    frame.insert(frame.end(), mask, mask + 4);
    size_t base = frame.size();
    frame.resize(base + n);
    for (size_t i = 0; i < n; ++i) frame[base + i] = data[i] ^ mask[i & 3];

    std::lock_guard<std::mutex> lk(sendMutex_);
    return sendAllLocked_(frame.data(), frame.size());
}

bool TciClient::sendAllLocked_(const uint8_t* data, size_t n)
{
    size_t sent = 0;
    while (sent < n)
    {
        int s;
        { std::lock_guard<std::mutex> lk(sockMutex_); s = sock_; }
        if (s < 0) return false;
        int k = (int)send(s, (const char*)data + sent, (int)(n - sent), 0);
        if (k <= 0) return false;
        sent += k;
    }
    return true;
}

bool TciClient::sendText(const std::string& text)
{
    if (!connected_.load()) return false;
    return sendFrame_(0x1, (const uint8_t*)text.data(), text.size());
}

bool TciClient::sendBinary(const uint8_t* data, size_t n)
{
    if (!connected_.load()) return false;
    return sendFrame_(0x2, data, n);
}
