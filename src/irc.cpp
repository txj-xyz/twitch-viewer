#include "irc.hpp"
#include "util.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <random>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/ssl.h>

namespace {

std::string unescape_tag(std::string_view v) {
    std::string out;
    out.reserve(v.size());
    for (size_t i = 0; i < v.size(); i++) {
        if (v[i] == '\\' && i + 1 < v.size()) {
            char c = v[++i];
            switch (c) {
            case 's': out += ' '; break;
            case ':': out += ';'; break;
            case 'r': out += '\r'; break;
            case 'n': out += '\n'; break;
            default: out += c; break;
            }
        } else {
            out += v[i];
        }
    }
    return out;
}

class TlsConn {
public:
    ~TlsConn() { close(); }

    bool connect(const char* host, const char* port, std::string& err) {
        addrinfo hints{}, *res = nullptr;
        hints.ai_socktype = SOCK_STREAM;
        if (int rc = getaddrinfo(host, port, &hints, &res); rc != 0) {
            err = gai_strerror(rc);
            return false;
        }
        for (addrinfo* ai = res; ai; ai = ai->ai_next) {
            fd_ = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
            if (fd_ < 0) continue;
            timeval tv{10, 0};
            setsockopt(fd_, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
            setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            if (::connect(fd_, ai->ai_addr, ai->ai_addrlen) == 0) break;
            ::close(fd_);
            fd_ = -1;
        }
        freeaddrinfo(res);
        if (fd_ < 0) {
            err = std::string("connect failed: ") + strerror(errno);
            return false;
        }

        ctx_ = SSL_CTX_new(TLS_client_method());
        SSL_CTX_set_default_verify_paths(ctx_);
        if (const char* ca = system_ca_bundle()) SSL_CTX_load_verify_locations(ctx_, ca, nullptr);
        SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER, nullptr);
        ssl_ = SSL_new(ctx_);
        SSL_set_fd(ssl_, fd_);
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
        fcntl(fd_, F_SETFL, fcntl(fd_, F_GETFL) | O_NONBLOCK);
        return true;
    }

    void close() {
        if (ssl_) {
            SSL_free(ssl_);
            ssl_ = nullptr;
        }
        if (ctx_) {
            SSL_CTX_free(ctx_);
            ctx_ = nullptr;
        }
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

    // Writes everything (waits on the socket if needed). Returns false on error.
    bool write_all(const std::string& data) {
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
                if (::poll(&p, 1, 5000) <= 0) return false;
                continue;
            }
            return false;
        }
        return true;
    }

    // Returns >0 bytes read, 0 if nothing available within timeout, -1 on error/close.
    int read_some(char* buf, int len, int timeout_ms) {
        if (SSL_pending(ssl_) == 0) {
            pollfd p{fd_, POLLIN, 0};
            int r = ::poll(&p, 1, timeout_ms);
            if (r < 0) return errno == EINTR ? 0 : -1;
            if (r == 0) return 0;
        }
        int n = SSL_read(ssl_, buf, len);
        if (n > 0) return n;
        int e = SSL_get_error(ssl_, n);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) return 0;
        return -1;
    }

private:
    int fd_ = -1;
    SSL_CTX* ctx_ = nullptr;
    SSL* ssl_ = nullptr;
};

}  // namespace

IrcMessage parse_irc(std::string_view line) {
    IrcMessage m;
    auto next_token = [&]() -> std::string_view {
        size_t sp = line.find(' ');
        std::string_view tok = line.substr(0, sp);
        line = sp == std::string_view::npos ? std::string_view() : line.substr(sp + 1);
        while (!line.empty() && line[0] == ' ') line.remove_prefix(1);
        return tok;
    };
    if (!line.empty() && line[0] == '@') {
        std::string_view tags = next_token().substr(1);
        while (!tags.empty()) {
            size_t semi = tags.find(';');
            std::string_view kv = tags.substr(0, semi);
            size_t eq = kv.find('=');
            if (eq == std::string_view::npos)
                m.tags[std::string(kv)] = "";
            else
                m.tags[std::string(kv.substr(0, eq))] = unescape_tag(kv.substr(eq + 1));
            if (semi == std::string_view::npos) break;
            tags.remove_prefix(semi + 1);
        }
    }
    if (!line.empty() && line[0] == ':') m.prefix = std::string(next_token().substr(1));
    m.command = std::string(next_token());
    while (!line.empty()) {
        if (line[0] == ':') {
            m.params.emplace_back(line.substr(1));
            break;
        }
        m.params.emplace_back(next_token());
    }
    return m;
}

void ChatClient::start() {
    if (thread_.joinable()) return;
    stop_ = false;
    thread_ = std::thread([this] { run(); });
}

void ChatClient::stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void ChatClient::set_credentials(const std::string& login, const std::string& token) {
    std::lock_guard lk(m_);
    if (login == login_ && token == token_) return;
    login_ = login;
    token_ = token;
    reconnect_ = true;
}

void ChatClient::set_channels(const std::vector<std::string>& channels) {
    std::lock_guard lk(m_);
    want_channels_ = channels;
}

void ChatClient::send_message(const std::string& channel, const std::string& text) {
    std::lock_guard lk(m_);
    outbox_.emplace_back(channel, text);
}

bool ChatClient::authenticated() const {
    std::lock_guard lk(m_);
    return !token_.empty();
}

void ChatClient::post_status(const std::string& s) {
    mq_.post([this, s] {
        if (on_status) on_status(s);
    });
}

void ChatClient::run() {
    int backoff = 1;
    std::mt19937 rng{std::random_device{}()};

    while (!stop_) {
        reconnect_ = false;
        std::string login, token;
        {
            std::lock_guard lk(m_);
            login = login_;
            token = token_;
        }
        bool anon = token.empty();
        post_status("Connecting...");

        TlsConn conn;
        std::string err;
        if (!conn.connect("irc.chat.twitch.tv", "6697", err)) {
            post_status("Connection failed: " + err);
            for (int i = 0; i < backoff * 10 && !stop_; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            backoff = std::min(backoff * 2, 30);
            continue;
        }

        std::string hello = "CAP REQ :twitch.tv/tags twitch.tv/commands\r\n";
        if (anon) {
            hello += "NICK justinfan" + std::to_string(10000 + rng() % 89999) + "\r\n";
        } else {
            std::string t = token.rfind("oauth:", 0) == 0 ? token : "oauth:" + token;
            hello += "PASS " + t + "\r\nNICK " + login + "\r\n";
        }
        if (!conn.write_all(hello)) {
            post_status("Disconnected (write failed)");
            continue;
        }
        post_status(anon ? "Connected (read-only)" : "Connected as " + login);
        backoff = 1;

        std::vector<std::string> joined;
        std::string inbuf;
        char buf[16384];
        auto last_rx = std::chrono::steady_clock::now();
        bool ping_sent = false;
        bool alive = true;

        while (alive && !stop_ && !reconnect_) {
            // Channel changes and outgoing messages.
            std::vector<std::string> want;
            std::vector<std::pair<std::string, std::string>> out;
            {
                std::lock_guard lk(m_);
                want = want_channels_;
                out.swap(outbox_);
            }
            std::string wbuf;
            auto has = [](const std::vector<std::string>& v, const std::string& c) {
                return std::find(v.begin(), v.end(), c) != v.end();
            };
            for (auto& c : joined)
                if (!has(want, c)) wbuf += "PART #" + c + "\r\n";
            for (auto& c : want)
                if (!c.empty() && !has(joined, c)) wbuf += "JOIN #" + c + "\r\n";
            joined = want;
            for (auto& [chan, msg] : out) {
                if (chan.empty() || anon || !has(joined, chan)) continue;
                std::string clean;
                for (char c : msg)
                    if (c != '\r' && c != '\n') clean += c;
                wbuf += "PRIVMSG #" + chan + " :" + clean + "\r\n";
            }
            if (!wbuf.empty() && !conn.write_all(wbuf)) break;

            int n = conn.read_some(buf, sizeof buf, 100);
            if (n < 0) break;
            auto now = std::chrono::steady_clock::now();
            if (n == 0) {
                // Keepalive: Twitch pings us every ~5 minutes; if silent too long, probe and then give up.
                auto idle = std::chrono::duration_cast<std::chrono::seconds>(now - last_rx).count();
                if (idle > 360 && !ping_sent) {
                    if (!conn.write_all("PING :tmi.twitch.tv\r\n")) break;
                    ping_sent = true;
                } else if (idle > 400) {
                    break;
                }
                continue;
            }
            last_rx = now;
            ping_sent = false;
            inbuf.append(buf, size_t(n));

            size_t pos;
            while ((pos = inbuf.find("\r\n")) != std::string::npos) {
                std::string line = inbuf.substr(0, pos);
                inbuf.erase(0, pos + 2);
                if (line.empty()) continue;
                IrcMessage msg = parse_irc(line);
                if (msg.command == "PING") {
                    if (!conn.write_all("PONG :" + msg.param(0) + "\r\n")) alive = false;
                    continue;
                }
                if (msg.command == "RECONNECT") {
                    alive = false;
                    break;
                }
                mq_.post([this, msg = std::move(msg)] {
                    if (on_message) on_message(msg);
                });
            }
        }
        conn.close();
        if (!stop_ && !reconnect_) {
            post_status("Disconnected, reconnecting...");
            for (int i = 0; i < 10 && !stop_; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}
