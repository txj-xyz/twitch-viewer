#include "tls.hpp"
#include "util.hpp"

#include <openssl/err.h>
#include <openssl/ssl.h>
#if defined(_WIN32)
#include <wincrypt.h>  // after OpenSSL: it defines macros that clash with OpenSSL type names
#endif

namespace {

// Windows has no CA bundle file: trust what is in the system's root certificate store.
void load_os_root_certs(SSL_CTX* ctx) {
#if defined(_WIN32)
    HCERTSTORE store = CertOpenSystemStoreW(0, L"ROOT");
    if (!store) return;
    X509_STORE* xs = SSL_CTX_get_cert_store(ctx);
    for (PCCERT_CONTEXT c = nullptr; (c = CertEnumCertificatesInStore(store, c)) != nullptr;) {
        const unsigned char* p = c->pbCertEncoded;
        if (X509* x = d2i_X509(nullptr, &p, long(c->cbCertEncoded))) {
            X509_STORE_add_cert(xs, x);
            X509_free(x);
        }
    }
    CertCloseStore(store, 0);
#else
    (void)ctx;
#endif
}

}  // namespace

bool TlsConn::connect(const char* host, const char* port, std::string& err) {
    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    if (int rc = getaddrinfo(host, port, &hints, &res); rc != 0) {
        err = gai_strerror(rc);
        return false;
    }
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        fd_ = sock_open(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd_ == kNoSocket) continue;
        sock_set_timeout(fd_, 10000);
        if (::connect(fd_, ai->ai_addr, int(ai->ai_addrlen)) == 0) break;
        err = sock_error();
        sock_close(fd_);
        fd_ = kNoSocket;
    }
    freeaddrinfo(res);
    if (fd_ == kNoSocket) {
        err = "connect failed: " + (err.empty() ? sock_error() : err);
        return false;
    }

    ctx_ = SSL_CTX_new(TLS_client_method());
    SSL_CTX_set_default_verify_paths(ctx_);
    if (const char* ca = system_ca_bundle()) SSL_CTX_load_verify_locations(ctx_, ca, nullptr);
    load_os_root_certs(ctx_);
    SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER, nullptr);
    ssl_ = SSL_new(ctx_);
    SSL_set_fd(ssl_, int(fd_));
    SSL_set_tlsext_host_name(ssl_, host);
#if OPENSSL_VERSION_MAJOR >= 4
    SSL_set1_dnsname(ssl_, host);
#else
    SSL_set1_host(ssl_, host);
#endif
    if (SSL_connect(ssl_) != 1) {
        char buf[256];
        ERR_error_string_n(ERR_get_error(), buf, sizeof buf);
        err = std::string("TLS handshake failed: ") + buf;
        return false;
    }
    sock_set_nonblocking(fd_);
    return true;
}

void TlsConn::close() {
    if (ssl_) {
        SSL_free(ssl_);
        ssl_ = nullptr;
    }
    if (ctx_) {
        SSL_CTX_free(ctx_);
        ctx_ = nullptr;
    }
    if (fd_ != kNoSocket) {
        sock_close(fd_);
        fd_ = kNoSocket;
    }
}

bool TlsConn::write_all(const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        int n = SSL_write(ssl_, data.data() + off, int(data.size() - off));
        if (n > 0) {
            off += size_t(n);
            continue;
        }
        int e = SSL_get_error(ssl_, n);
        if (e == SSL_ERROR_WANT_WRITE || e == SSL_ERROR_WANT_READ) {
            pollfd p{fd_, short(e == SSL_ERROR_WANT_WRITE ? POLLOUT : POLLIN), 0};
            if (sock_poll(&p, 1, 5000) <= 0) return false;
            continue;
        }
        return false;
    }
    return true;
}

int TlsConn::read_some(char* buf, int len, int timeout_ms) {
    if (SSL_pending(ssl_) == 0) {
        pollfd p{fd_, POLLIN, 0};
        int r = sock_poll(&p, 1, timeout_ms);
        if (r < 0) return sock_interrupted() ? 0 : -1;
        if (r == 0) return 0;
    }
    int n = SSL_read(ssl_, buf, len);
    if (n > 0) return n;
    int e = SSL_get_error(ssl_, n);
    if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) return 0;
    return -1;
}
