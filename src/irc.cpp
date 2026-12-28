#include "irc.hpp"
#include "tls.hpp"
#include "util.hpp"

#include <algorithm>
#include <chrono>
#include <random>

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
