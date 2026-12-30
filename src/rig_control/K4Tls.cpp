//=========================================================================
// Name:            K4Tls.cpp
// License:         GPL-3.0-or-later
//=========================================================================
#include "K4Tls.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#if defined(_WIN32)
  #include <winsock2.h>
  #include <windows.h>
  static void* dlOpen(const char* n) { return (void*)LoadLibraryA(n); }
  static void* dlSym(void* h, const char* s) { return (void*)GetProcAddress((HMODULE)h, s); }
  static const char* const SSL_NAMES[] = { "libssl-3-x64.dll", "libssl-3-arm64.dll", "libssl-3.dll", nullptr };
#else
  #include <dlfcn.h>
  #include <sys/select.h>
  typedef int SOCKET;
  static void* dlOpen(const char* n) { return dlopen(n, RTLD_NOW | RTLD_LOCAL); }
  static void* dlSym(void* h, const char* s) { return dlsym(h, s); }
  #if defined(__APPLE__)
    // Full paths only: macOS ends a program that loads its own, unversioned libssl.
    static const char* const SSL_NAMES[] = {
        "@executable_path/../libs/libssl.3.dylib",
        "/opt/local/libexec/openssl3/lib/libssl.3.dylib", "/opt/local/lib/libssl.3.dylib",
        "/opt/homebrew/opt/openssl@3/lib/libssl.3.dylib", "/usr/local/opt/openssl@3/lib/libssl.3.dylib", nullptr };
  #else
    static const char* const SSL_NAMES[] = { "libssl.so.3", nullptr };
  #endif
#endif

namespace {

// From OpenSSL 3's headers, which FreeDV isn't built with.
constexpr int CTRL_SET_MIN_PROTO_VERSION = 123, CTRL_SET_MAX_PROTO_VERSION = 124;
constexpr long TLS1_2 = 0x0303;
constexpr int ERROR_WANT_READ = 2, ERROR_WANT_WRITE = 3;

typedef unsigned int (*PskFn)(void*, const char*, char*, unsigned int, unsigned char*, unsigned int);

struct OpenSsl
{
    const void* (*TLS_client_method)();
    void* (*SSL_CTX_new)(const void*);
    void  (*SSL_CTX_free)(void*);
    long  (*SSL_CTX_ctrl)(void*, int, long, void*);
    int   (*SSL_CTX_set_cipher_list)(void*, const char*);
    void  (*SSL_CTX_set_psk_client_callback)(void*, PskFn);
    void* (*SSL_new)(void*);
    void  (*SSL_free)(void*);
    int   (*SSL_set_fd)(void*, int);
    int   (*SSL_set_ex_data)(void*, int, void*);
    void* (*SSL_get_ex_data)(const void*, int);
    int   (*SSL_connect)(void*);
    int   (*SSL_read)(void*, void*, int);
    int   (*SSL_write)(void*, const void*, int);
    int   (*SSL_pending)(const void*);
    int   (*SSL_get_error)(const void*, int);
    bool  ok;

    OpenSsl() : ok(false)
    {
        void* lib = nullptr;
        for (int i = 0; SSL_NAMES[i] && !lib; ++i) lib = dlOpen(SSL_NAMES[i]);
        if (!lib) return;
        ok = true;
        // (Never unloaded: OpenSSL has clean-up of its own to run at exit.)
#define LOAD(name) name = (decltype(name))dlSym(lib, #name); ok = ok && name
        LOAD(TLS_client_method); LOAD(SSL_CTX_new); LOAD(SSL_CTX_free); LOAD(SSL_CTX_ctrl);
        LOAD(SSL_CTX_set_cipher_list); LOAD(SSL_CTX_set_psk_client_callback); LOAD(SSL_new); LOAD(SSL_free);
        LOAD(SSL_set_fd); LOAD(SSL_set_ex_data); LOAD(SSL_get_ex_data); LOAD(SSL_connect);
        LOAD(SSL_read); LOAD(SSL_write); LOAD(SSL_pending); LOAD(SSL_get_error);
#undef LOAD
    }
};

OpenSsl& openssl()
{
    static OpenSsl instance;
    return instance;
}

// Whether the socket is ready to read (or write) within the time.
bool waitFor(int socket, bool toWrite, int timeoutMs)
{
    if (socket < 0) return false;
    fd_set set;
    FD_ZERO(&set);
    FD_SET((SOCKET)socket, &set);
    struct timeval tv;
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    return select(socket + 1, toWrite ? nullptr : &set, toWrite ? &set : nullptr, nullptr, &tv) > 0;
}

struct Deadline
{
    std::chrono::steady_clock::time_point at;
    explicit Deadline(int ms) : at(std::chrono::steady_clock::now() + std::chrono::milliseconds(ms)) {}
    int left() const
    {
        return (int)std::max<long long>(0, std::chrono::duration_cast<std::chrono::milliseconds>(
            at - std::chrono::steady_clock::now()).count());
    }
};

} // namespace

bool K4Tls::available() { return openssl().ok; }

unsigned int K4Tls::onPsk_(void* ssl, const char*, char* identity, unsigned int identitySize,
                           unsigned char* psk, unsigned int pskSize)
{
    auto self = (K4Tls*)openssl().SSL_get_ex_data(ssl, 0);
    if (!self || identitySize == 0 || self->password_.size() > pskSize) return 0;
    identity[0] = 0;                         // the K4 goes by the key alone
    std::memcpy(psk, self->password_.data(), self->password_.size());
    return (unsigned int)self->password_.size();
}

bool K4Tls::open(int socket, const std::string& password, int timeoutMs, std::string& error)
{
    close();
    OpenSsl& o = openssl();
    if (!o.ok)
    {
        error = "OpenSSL 3 was not found";
        return false;
    }
    std::lock_guard<std::mutex> lk(mutex_);
    password_ = password;
    context_ = o.SSL_CTX_new(o.TLS_client_method());
    if (!context_) { error = "OpenSSL could not be started"; return false; }
    // There's no certificate to check: that both ends have the key is what
    // proves each to the other, so only suites that use it are offered.
    o.SSL_CTX_ctrl(context_, CTRL_SET_MIN_PROTO_VERSION, TLS1_2, nullptr);
    o.SSL_CTX_ctrl(context_, CTRL_SET_MAX_PROTO_VERSION, TLS1_2, nullptr);
    if (o.SSL_CTX_set_cipher_list(context_, "PSK:!kRSAPSK:!eNULL") != 1)
    {
        error = "this OpenSSL has no pre-shared keys";
        return false;
    }
    o.SSL_CTX_set_psk_client_callback(context_, &K4Tls::onPsk_);
    void* ssl = o.SSL_new(context_);
    if (!ssl) { error = "OpenSSL could not be started"; return false; }
    o.SSL_set_ex_data(ssl, 0, this);
    o.SSL_set_fd(ssl, socket);
    const Deadline deadline(timeoutMs);
    for (;;)
    {
        const int r = o.SSL_connect(ssl);
        if (r == 1) break;
        const int why = o.SSL_get_error(ssl, r);
        if ((why != ERROR_WANT_READ && why != ERROR_WANT_WRITE) || deadline.left() == 0
            || !waitFor(socket, why == ERROR_WANT_WRITE, deadline.left()))
        {
            o.SSL_free(ssl);
            error = "the encrypted connection was refused";
            return false;
        }
    }
    ssl_ = ssl;
    return true;
}

void K4Tls::close()
{
    std::lock_guard<std::mutex> lk(mutex_);
    if (ssl_) openssl().SSL_free(ssl_);
    if (context_) openssl().SSL_CTX_free(context_);
    ssl_ = context_ = nullptr;
}

int K4Tls::read(int socket, void* data, size_t n, int timeoutMs)
{
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        {
            std::lock_guard<std::mutex> lk(mutex_);
            if (!ssl_) return -1;
            const int r = openssl().SSL_read(ssl_, data, (int)n);
            if (r > 0) return r;
            const int why = openssl().SSL_get_error(ssl_, r);
            if (why != ERROR_WANT_READ && why != ERROR_WANT_WRITE) return -1;
        }
        if (attempt == 0 && !waitFor(socket, false, timeoutMs)) return 0;
    }
    return 0;
}

bool K4Tls::write(int socket, const void* data, size_t n, int timeoutMs)
{
    std::lock_guard<std::mutex> lk(mutex_);
    const Deadline deadline(timeoutMs);
    while (ssl_)
    {
        const int r = openssl().SSL_write(ssl_, data, (int)n);
        if (r > 0) return true;              // (all of it, OpenSSL being left at its default)
        const int why = openssl().SSL_get_error(ssl_, r);
        if ((why != ERROR_WANT_READ && why != ERROR_WANT_WRITE) || deadline.left() == 0
            || !waitFor(socket, why == ERROR_WANT_WRITE, deadline.left()))
            return false;
    }
    return false;
}
