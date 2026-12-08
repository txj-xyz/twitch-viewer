#include "net.hpp"

#include <cerrno>
#include <cstring>

#if defined(_WIN32)

void net_init() {
    WSADATA d;
    WSAStartup(MAKEWORD(2, 2), &d);
}

sock_t sock_open(int family, int type, int protocol) {
    // WSA_FLAG_NO_HANDLE_INHERIT keeps the socket out of child processes.
    return WSASocketW(family, type, protocol, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
}

sock_t sock_accept(sock_t listener) { return ::accept(listener, nullptr, nullptr); }
void sock_close(sock_t s) { ::closesocket(s); }
int sock_poll(pollfd* fds, unsigned n, int timeout_ms) { return ::WSAPoll(fds, ULONG(n), timeout_ms); }

void sock_set_timeout(sock_t s, int ms) {
    DWORD v = DWORD(ms);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&v), sizeof v);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&v), sizeof v);
}

void sock_set_nonblocking(sock_t s) {
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
}

long sock_send(sock_t s, const char* data, size_t len) { return ::send(s, data, int(len), 0); }
long sock_recv(sock_t s, char* buf, size_t len) { return ::recv(s, buf, int(len), 0); }

std::string sock_error() {
    int code = WSAGetLastError();
    char buf[256] = {};
    if (FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, DWORD(code), 0, buf,
                       sizeof buf, nullptr) == 0)
        return "socket error " + std::to_string(code);
    std::string s = buf;
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '.')) s.pop_back();
    return s;
}

bool sock_interrupted() { return WSAGetLastError() == WSAEINTR; }

#else

#include <csignal>
#include <fcntl.h>
#include <unistd.h>

void net_init() { std::signal(SIGPIPE, SIG_IGN); }

static sock_t cloexec(sock_t s) {
    if (s >= 0) fcntl(s, F_SETFD, fcntl(s, F_GETFD) | FD_CLOEXEC);
    return s;
}

sock_t sock_open(int family, int type, int protocol) { return cloexec(::socket(family, type, protocol)); }
sock_t sock_accept(sock_t listener) { return cloexec(::accept(listener, nullptr, nullptr)); }
void sock_close(sock_t s) { ::close(s); }
int sock_poll(pollfd* fds, unsigned n, int timeout_ms) { return ::poll(fds, nfds_t(n), timeout_ms); }

void sock_set_timeout(sock_t s, int ms) {
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}

void sock_set_nonblocking(sock_t s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK); }

long sock_send(sock_t s, const char* data, size_t len) { return long(::send(s, data, len, 0)); }
long sock_recv(sock_t s, char* buf, size_t len) { return long(::recv(s, buf, len, 0)); }

std::string sock_error() { return strerror(errno); }
bool sock_interrupted() { return errno == EINTR; }

#endif
