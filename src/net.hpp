#pragma once
// The little bit of BSD sockets that differs between Linux/macOS and Windows (Winsock).
#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using sock_t = SOCKET;
inline constexpr sock_t kNoSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
using sock_t = int;
inline constexpr sock_t kNoSocket = -1;
#endif

// Once at startup: Winsock setup on Windows; on Linux/macOS, writes to a closed socket
// return an error instead of killing the process with SIGPIPE.
void net_init();

// A TCP socket that is not inherited by child processes; kNoSocket on failure.
sock_t sock_open(int family, int type, int protocol);
sock_t sock_accept(sock_t listener);
void sock_close(sock_t s);
int sock_poll(pollfd* fds, unsigned n, int timeout_ms);
void sock_set_timeout(sock_t s, int ms);  // send and receive timeouts
void sock_set_nonblocking(sock_t s);
long sock_send(sock_t s, const char* data, size_t len);
long sock_recv(sock_t s, char* buf, size_t len);
// Text for the last socket error on this thread.
std::string sock_error();
// Whether the last failed poll was only interrupted by a signal.
bool sock_interrupted();
