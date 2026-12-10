#include "oauth.hpp"

#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <random>
#include <vector>

#include "http.hpp"
#include "util.hpp"

namespace oauth {

namespace {

constexpr double kTimeoutSec = 600;  // give up if the browser never comes back

// Served at the redirect URL. Twitch puts the token in the URL fragment, which browsers never send
// to the server, so this page posts it back. A refusal arrives in the query string instead.
const char* kPage = R"(<!DOCTYPE html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>Twitch Viewer sign-in</title>
<style>
body{margin:0;height:100vh;display:flex;align-items:center;justify-content:center;
  background:#18181b;color:#efeff1;font:16px/1.5 system-ui,sans-serif}
main{max-width:28em;padding:2em;text-align:center}
h1{font-size:1.3em;color:#bf94ff;margin:0 0 .5em}
</style></head>
<body><main><h1>Twitch Viewer</h1><p id="m">Finishing sign-in&hellip;</p></main>
<script>
const m = document.getElementById('m');
const frag = new URLSearchParams(location.hash.slice(1));
const query = new URLSearchParams(location.search);
history.replaceState(null, '', location.pathname);  // keep the token out of the history
const body = frag.has('access_token') ? frag : query.has('error') ? query : null;
if (!body) {
  m.textContent = 'Nothing to do here. Start signing in from the app.';
} else {
  fetch('/callback', {method: 'POST', body: body.toString(),
                      headers: {'Content-Type': 'application/x-www-form-urlencoded'}})
    .then(r => r.text()).then(t => { m.textContent = t; })
    .catch(() => { m.textContent = 'Could not reach Twitch Viewer. Is it still open?'; });
}
</script></body></html>
)";

bool send_all(sock_t fd, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        long n = sock_send(fd, data.data() + off, data.size() - off);
        if (n <= 0) return false;
        off += size_t(n);
    }
    return true;
}

void respond(sock_t fd, const char* status, const char* type, const std::string& body) {
    send_all(fd, std::string("HTTP/1.1 ") + status + "\r\nContent-Type: " + type +
                     "\r\nCache-Control: no-store\r\nContent-Length: " + std::to_string(body.size()) +
                     "\r\nConnection: close\r\n\r\n" + body);
}

int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string url_decode(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '+') {
            out += ' ';
        } else if (s[i] == '%' && i + 2 < s.size() && hexval(s[i + 1]) >= 0 && hexval(s[i + 2]) >= 0) {
            out += char(hexval(s[i + 1]) * 16 + hexval(s[i + 2]));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::string form_value(const std::string& form, const char* key) {
    for (auto& kv : split(form, '&')) {
        size_t eq = kv.find('=');
        if (url_decode(std::string_view(kv).substr(0, eq)) == key)
            return eq == std::string::npos ? std::string() : url_decode(std::string_view(kv).substr(eq + 1));
    }
    return {};
}

std::string random_state() {
    std::random_device rd;
    static const char* hex = "0123456789abcdef";
    std::string s;
    for (int i = 0; i < 8; i++) {
        unsigned v = rd();
        for (int k = 0; k < 4; k++) s += hex[(v >> (k * 4)) & 15];
    }
    return s;
}

bool addr_in_use() {
#if defined(_WIN32)
    return WSAGetLastError() == WSAEADDRINUSE || WSAGetLastError() == WSAEACCES;
#else
    return errno == EADDRINUSE;
#endif
}

sock_t listen_on(int family, std::string& err, bool& in_use) {
    sock_t fd = sock_open(family, SOCK_STREAM, 0);
    if (fd == kNoSocket) {
        err = sock_error();
        return kNoSocket;
    }
    int on = 1;
#if defined(_WIN32)
    // Don't let another program bind the same port and see the redirect.
    setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof on);
#else
    // Allow signing in again right away (old connections may still be in TIME_WAIT).
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#endif
    int rc;
    if (family == AF_INET6) {
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&on), sizeof on);
        sockaddr_in6 a{};
        a.sin6_family = AF_INET6;
        a.sin6_addr.s6_addr[15] = 1;  // ::1
        a.sin6_port = htons(kPort);
        rc = ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    } else {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(kPort);
        rc = ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    }
    if (rc < 0 || ::listen(fd, 8) < 0) {
        in_use = addr_in_use();
        err = sock_error();
        sock_close(fd);
        return kNoSocket;
    }
    return fd;
}

}  // namespace

std::string redirect_uri() { return "http://localhost:" + std::to_string(kPort); }

std::string Listener::start(const std::string& client_id, const std::string& scopes,
                            std::function<void(Result)> done, std::string& err) {
    stop();
    bool in_use = false;
    fds_[0] = listen_on(AF_INET, err, in_use);
    if (fds_[0] == kNoSocket) {
        if (in_use)
            err = "Port " + std::to_string(kPort) +
                  " is already in use, so the browser can't hand the sign-in back. Close whatever is using it "
                  "(another copy of this app?) and try again.";
        return {};
    }
    // "localhost" may resolve to ::1 first; listen there too if the system has IPv6.
    std::string err6;
    fds_[1] = listen_on(AF_INET6, err6, in_use);

    state_ = random_state();
    done_ = std::move(done);
    stop_ = false;
    thread_ = std::thread([this] { loop(); });
    return "https://id.twitch.tv/oauth2/authorize?" + form_encode({{"response_type", "token"},
                                                                   {"client_id", client_id},
                                                                   {"redirect_uri", redirect_uri()},
                                                                   {"scope", scopes},
                                                                   {"state", state_},
                                                                   {"force_verify", "true"}});
}

void Listener::stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    for (auto& fd : fds_) {
        if (fd != kNoSocket) sock_close(fd);
        fd = kNoSocket;
    }
}

void Listener::loop() {
    auto t0 = std::chrono::steady_clock::now();
    while (!stop_) {
        if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() > kTimeoutSec) {
            done_({"", "Sign-in timed out. Try again."});
            break;
        }
        pollfd p[2];
        unsigned n = 0;
        for (sock_t fd : fds_)
            if (fd != kNoSocket) p[n++] = {fd, POLLIN, 0};
        if (sock_poll(p, n, 200) <= 0) continue;
        bool finished = false;
        for (unsigned i = 0; i < n && !finished; i++) {
            if (!(p[i].revents & POLLIN)) continue;
            sock_t c = sock_accept(p[i].fd);
            if (c == kNoSocket) continue;
            finished = handle(c);
            sock_close(c);
        }
        if (finished) break;
    }
    // Stop listening now rather than when stop() is called.
    for (auto& fd : fds_) {
        if (fd != kNoSocket) sock_close(fd);
        fd = kNoSocket;
    }
}

bool Listener::handle(sock_t fd) {
    sock_set_timeout(fd, 2000);
    std::string req;
    char buf[4096];
    size_t head_end;
    while ((head_end = req.find("\r\n\r\n")) == std::string::npos) {
        if (req.size() > 16384) return false;
        long n = sock_recv(fd, buf, sizeof buf);
        if (n <= 0) return false;  // e.g. a browser's speculative connection that was never used
        req.append(buf, size_t(n));
    }
    auto parts = split(req.substr(0, req.find("\r\n")), ' ');
    if (parts.size() < 2) return false;
    const std::string& method = parts[0];
    std::string path = parts[1].substr(0, parts[1].find('?'));

    if (method == "GET" && path == "/") {
        respond(fd, "200 OK", "text/html; charset=utf-8", kPage);
        return false;
    }
    if (method != "POST" || path != "/callback") {
        respond(fd, "404 Not Found", "text/plain", "Not found");
        return false;
    }

    size_t len = 0;
    std::string lower = req.substr(0, head_end);
    for (auto& ch : lower) ch = char(std::tolower((unsigned char)ch));
    if (size_t p = lower.find("\r\ncontent-length:"); p != std::string::npos) len = std::strtoul(lower.c_str() + p + 17, nullptr, 10);
    if (len > 16384) return false;
    std::string body = req.substr(head_end + 4);
    while (body.size() < len) {
        long n = sock_recv(fd, buf, sizeof buf);
        if (n <= 0) return false;
        body.append(buf, size_t(n));
    }
    body.resize(len);

    const char* text = "text/plain; charset=utf-8";
    if (form_value(body, "state") != state_) {
        // A tab left over from an earlier attempt: ignore it and keep waiting for the current one.
        respond(fd, "400 Bad Request", text, "This sign-in page is out of date. Start signing in again from the app.");
        return false;
    }
    std::string token = form_value(body, "access_token");
    if (!token.empty()) {
        respond(fd, "200 OK", text, "You're signed in. You can close this tab and go back to Twitch Viewer.");
        done_({token, ""});
        return true;
    }
    std::string error = form_value(body, "error");
    if (error.empty()) {
        respond(fd, "400 Bad Request", text, "Twitch didn't send a sign-in token. Try again from the app.");
        return false;
    }
    std::string desc = form_value(body, "error_description");
    Result r{"", error == "access_denied" ? "Sign-in was cancelled on Twitch."
                                          : "Twitch refused the sign-in: " + (desc.empty() ? error : desc)};
    respond(fd, "200 OK", text, r.error + " You can close this tab.");
    done_(r);
    return true;
}

}  // namespace oauth
