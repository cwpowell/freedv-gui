//=========================================================================
// Name:            K4Transport.cpp
// License:         GPL-3.0-or-later
//=========================================================================
#include "K4Transport.h"

#include <cstring>
#include <chrono>

#if defined(_WIN32)
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #define CLOSESOCK closesocket
  static bool wsaStarted = false;
  static void ensureWsa() { if (!wsaStarted) { WSADATA w; WSAStartup(MAKEWORD(2,2), &w); wsaStarted = true; } }
  static bool wouldBlock() { int e = WSAGetLastError(); return e == WSAETIMEDOUT || e == WSAEWOULDBLOCK || e == WSAEINTR; }
  static void setRecvTimeout(int s, int ms) { DWORD t = ms; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&t, sizeof(t)); }
  static void setSendTimeout(int s, int ms) { DWORD t = ms; setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&t, sizeof(t)); }
#else
  #include <sys/socket.h>
  #include <sys/time.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <netdb.h>
  #include <unistd.h>
  #include <fcntl.h>
  #include <sys/select.h>
  #include <cerrno>
  #define CLOSESOCK ::close
  typedef int SOCKET;
  static void ensureWsa() {}
  static bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
  static void setRecvTimeout(int s, int ms) { struct timeval tv; tv.tv_sec = ms / 1000; tv.tv_usec = (ms % 1000) * 1000; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)); }
  static void setSendTimeout(int s, int ms) { struct timeval tv; tv.tv_sec = ms / 1000; tv.tv_usec = (ms % 1000) * 1000; setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)); }
#endif

static void setNonBlocking(int s, bool on)
{
#if defined(_WIN32)
    u_long value = on ? 1 : 0;
    ioctlsocket(s, FIONBIO, &value);
#else
    const int flags = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, on ? flags | O_NONBLOCK : flags & ~O_NONBLOCK);
#endif
}

K4Transport::K4Transport()
    : port_(0), running_(false), connected_(false), sock_(-1)
{
    ensureWsa();
    parser_.onPacket = [this](uint8_t, const uint8_t*, size_t){ setConnected_(true); };
    parser_.onCat   = [this](const std::string& c){ if (onCat_) onCat_(c); };
    parser_.onAudio = [this](const uint8_t* p, size_t n){ if (onAudio_) onAudio_(p, n); };
    parser_.onError = [this](const std::string& e){ logMsg_("K4: " + e); };
}

K4Transport::~K4Transport() { stop(); }

void K4Transport::start(const std::string& host, int port, const std::string& password, bool encrypt)
{
    if (running_.exchange(true)) return;
    host_ = host;
    port_ = port;
    password_ = password;
    encrypt_ = encrypt;
    thread_ = std::thread(&K4Transport::run_, this);
}

void K4Transport::stop()
{
    if (!running_.exchange(false)) return;
    shutdownSock_();
    if (thread_.joinable()) thread_.join();
    setConnected_(false);
}

void K4Transport::setConnected_(bool c)
{
    bool was = connected_.exchange(c);
    if (was != c && onState_) onState_(c);
}

void K4Transport::shutdownSock_()
{
    std::lock_guard<std::mutex> lk(sockMutex_);
#if defined(_WIN32)
    if (sock_ >= 0) shutdown(sock_, SD_BOTH);
#else
    if (sock_ >= 0) shutdown(sock_, SHUT_RDWR);
#endif
}

void K4Transport::closeSock_()
{
    shutdownSock_();
    // Once nothing's being sent: the number could be another file's by then.
    std::lock_guard<std::mutex> sending(sendMutex_);
    tls_.close();
    std::lock_guard<std::mutex> lk(sockMutex_);
    if (sock_ >= 0) CLOSESOCK(sock_);
    sock_ = -1;
}

void K4Transport::run_()
{
    while (running_.load())
    {
        if (connectOnce_())
        {
            readLoop_();                     // connected from the first packet on
            if (!connected_.load() && running_.load())
                logMsg_("K4: the K4 at " + host_ + " failed to accept the connection. Check the password, "
                        "and that remote access is on at the K4");
            setConnected_(false);
        }
        closeSock_();
        parser_.clear();
        for (int i = 0; i < 10 && running_.load(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

// A connect() that gives up after a few seconds, or as soon as stop() is called,
// rather than when the system does (over a minute, with the K4 off).
int K4Transport::connectTo_(const struct addrinfo* a, std::string& error)
{
    int s = (int)socket(a->ai_family, a->ai_socktype, a->ai_protocol);
    if (s < 0) return -1;
    setNonBlocking(s, true);
    int code = 0;
    if (connect(s, a->ai_addr, (int)a->ai_addrlen) != 0)
    {
#if defined(_WIN32)
        code = WSAGetLastError();
        const bool pending = code == WSAEWOULDBLOCK;
#else
        code = errno;
        const bool pending = code == EINPROGRESS;
#endif
        for (int i = 0; pending && i < 50 && running_.load(); ++i)
        {
            fd_set writable, failed;
            FD_ZERO(&writable); FD_SET((SOCKET)s, &writable);
            FD_ZERO(&failed);   FD_SET((SOCKET)s, &failed);
            struct timeval tv = { 0, 100000 };
            if (select(s + 1, nullptr, &writable, &failed, &tv) > 0)
            {
                socklen_t size = sizeof(code);
                getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&code, &size);
                break;
            }
        }
    }
    if (code != 0)
    {
#if defined(_WIN32)
        error = "error " + std::to_string(code);
#else
        error = code == EINPROGRESS ? "no answer" : std::strerror(code);
  #if defined(__APPLE__)
        // What macOS says when it hasn't been allowed.
        if (code == EHOSTUNREACH)
            error += "; if the K4 is on this network, allow FreeDV in System Settings > Privacy & Security > Local Network";
  #endif
#endif
        CLOSESOCK(s);
        return -1;
    }
    setNonBlocking(s, false);
    return s;
}

bool K4Transport::connectOnce_()
{
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    std::string portStr = std::to_string(port_);
    if (getaddrinfo(host_.c_str(), portStr.c_str(), &hints, &res) != 0 || !res)
    {
        logMsg_("K4: cannot resolve " + host_);
        return false;
    }
    int s = -1;
    std::string error;
    for (struct addrinfo* a = res; a && s < 0 && running_.load(); a = a->ai_next)
        s = connectTo_(a, error);
    freeaddrinfo(res);
    if (s < 0)
    {
        logMsg_("K4: cannot connect to " + host_ + ":" + portStr + (error.empty() ? "" : " (" + error + ")"));
        return false;
    }
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
    setRecvTimeout(s, 200);
    setSendTimeout(s, 2000);
    {
        std::lock_guard<std::mutex> lk(sockMutex_);
        sock_ = s;
    }
    if (encrypt_)
    {
        // (The time to give the K4 to answer includes a wrong key's: it says no.)
        std::string error;
        setNonBlocking(s, true);
        if (!tls_.open(s, password_, 10000, error))
        {
            logMsg_("K4: cannot connect to " + host_ + ":" + portStr + " (" + error + ")" +
                (K4Tls::available() ? ". Check the password, and that this is the K4's encrypted port, normally 9204"
                                    : ". Install OpenSSL 3, or turn Encrypt off"));
            return false;
        }
        logMsg_("K4: connected to " + host_ + ":" + portStr + ", encrypted");
        return true;
    }
    // Plain (9205) authentication: the raw lowercase SHA-384 hex digest.
    std::string auth = K4Protocol::build_authentication(password_);
    {
        std::lock_guard<std::mutex> lk(sendMutex_);
        if (!sendAllLocked_((const uint8_t*)auth.data(), auth.size()))
        {
            logMsg_("K4: failed to send authentication");
            return false;
        }
    }
    logMsg_("K4: connected to " + host_ + ":" + portStr + " (auth sent)");
    return true;
}

void K4Transport::readLoop_()
{
    parser_.clear();
    uint8_t buf[65536];
    const auto began = std::chrono::steady_clock::now();
    while (running_.load())
    {
        int s;
        { std::lock_guard<std::mutex> lk(sockMutex_); s = sock_; }
        if (s < 0) return;
        if (encrypt_)
        {
            const int k = tls_.read(s, buf, sizeof(buf), 200);
            if (k < 0) return;
            if (k > 0) parser_.parse(buf, (size_t)k);
            else if (!connected_.load() && std::chrono::steady_clock::now() - began > std::chrono::seconds(10)) return;
            continue;
        }
        int n = (int)recv(s, (char*)buf, sizeof(buf), 0);
        if (n > 0)
            parser_.parse(buf, (size_t)n);
        else if (n == 0)
            return;                          // peer closed (e.g. wrong password)
        else if (!wouldBlock())
            return;                          // real error
        // else: recv timeout -> loop, re-check running_
        if (!connected_.load() && std::chrono::steady_clock::now() - began > std::chrono::seconds(10))
            return;                          // connected to something that isn't a K4
    }
}

bool K4Transport::sendAllLocked_(const uint8_t* data, size_t n)
{
    if (encrypt_)
    {
        int s;
        { std::lock_guard<std::mutex> lk(sockMutex_); s = sock_; }
        if (tls_.write(s, data, n, 2000)) return true;
        shutdownSock_();                     // as below
        return false;
    }
    size_t sent = 0;
    while (sent < n)
    {
        int s;
        { std::lock_guard<std::mutex> lk(sockMutex_); s = sock_; }
        if (s < 0) return false;
        int k = (int)send(s, (const char*)data + sent, (int)(n - sent), 0);
        if (k <= 0)
        {
            // Stalled or lost. Part of a packet may have gone, so nothing can
            // follow it on this connection: start another.
            shutdownSock_();
            return false;
        }
        sent += k;
    }
    return true;
}

bool K4Transport::sendCat(const std::string& command)
{
    if (!connected_.load()) return false;
    K4Protocol::Bytes pkt = K4Protocol::build_cat_packet(command);
    std::lock_guard<std::mutex> lk(sendMutex_);
    return sendAllLocked_(pkt.data(), pkt.size());
}

bool K4Transport::sendAudioPacket(const K4Protocol::Bytes& packet)
{
    if (!connected_.load()) return false;
    std::lock_guard<std::mutex> lk(sendMutex_);
    return sendAllLocked_(packet.data(), packet.size());
}
