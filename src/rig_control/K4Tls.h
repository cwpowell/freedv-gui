//=========================================================================
// Name:            K4Tls.h
// Purpose:         TLS 1.2 with a pre-shared key (the K4's remote password), as
//                  the K4 has it on port 9204. FreeDV is built with LibreSSL,
//                  which has no pre-shared keys, so this uses OpenSSL 3, loaded
//                  at RUNTIME and only when encryption is asked for.
// License:         GPL-3.0-or-later.
//=========================================================================
#ifndef K4_TLS_H
#define K4_TLS_H

#include <cstddef>
#include <mutex>
#include <string>

class K4Tls
{
public:
    ~K4Tls() { close(); }

    // Whether OpenSSL is there to use.
    static bool available();

    // The handshake, on a connected, non-blocking socket. False, with error set,
    // if it isn't done within the time.
    bool open(int socket, const std::string& password, int timeoutMs, std::string& error);
    void close();
    bool isOpen() const { return ssl_ != nullptr; }

    // As recv(): what was read, 0 when there's nothing within timeoutMs, or -1
    // when the connection has ended. Any thread can write meanwhile.
    int read(int socket, void* data, size_t n, int timeoutMs);

    // All of it, or false if it couldn't be sent within timeoutMs.
    bool write(int socket, const void* data, size_t n, int timeoutMs);

private:
    static unsigned int onPsk_(void* ssl, const char* hint, char* identity, unsigned int identitySize,
                               unsigned char* psk, unsigned int pskSize);

    std::mutex mutex_;                       // OpenSSL takes one call at a time per connection
    void* context_ = nullptr;
    void* ssl_ = nullptr;
    std::string password_;
};

#endif // K4_TLS_H
