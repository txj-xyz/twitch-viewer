#pragma once
#include <string>

#include "net.hpp"

typedef struct ssl_ctx_st SSL_CTX;
typedef struct ssl_st SSL;

// A blocking-connect, then non-blocking TLS client connection with certificate checks.
// Used from one thread at a time (chat and channel events each have their own).
class TlsConn {
public:
    TlsConn() = default;
    ~TlsConn() { close(); }
    TlsConn(const TlsConn&) = delete;
    TlsConn& operator=(const TlsConn&) = delete;

    bool connect(const char* host, const char* port, std::string& err);
    void close();
    // Writes everything (waits on the socket if needed). Returns false on error.
    bool write_all(const std::string& data);
    // Returns >0 bytes read, 0 if nothing available within timeout, -1 on error/close.
    int read_some(char* buf, int len, int timeout_ms);

private:
    sock_t fd_ = kNoSocket;
    SSL_CTX* ctx_ = nullptr;
    SSL* ssl_ = nullptr;
};
