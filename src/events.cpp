#include "events.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <random>

#include <nlohmann/json.hpp>

#include "tls.hpp"
#include "util.hpp"

using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

namespace {

constexpr const char* kHost = "hermes.twitch.tv";
constexpr size_t kMaxMessage = 4 << 20;

std::string jstr(const json& j, const char* key) {
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}
long long jnum(const json& j, const char* key) {
    auto it = j.find(key);
    return it != j.end() && it->is_number() ? it->get<long long>() : 0;
}
const json& jobj(const json& j, const char* key) {
    static const json empty = json::object();
    auto it = j.find(key);
    return it != j.end() && it->is_object() ? *it : empty;
}
const json& jarr(const json& j, const char* key) {
    static const json empty = json::array();
    auto it = j.find(key);
    return it != j.end() && it->is_array() ? *it : empty;
}

std::string random_id() { return twitch::random_device_id().substr(0, 21); }

// WebSocket framing (RFC 6455), client side.
class WebSocket {
public:
    bool connect(const std::string& path, std::string& err) {
        if (!conn_.connect(kHost, "443", err)) return false;
        std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + kHost +
                          "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nOrigin: https://www.twitch.tv\r\n"
                          "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " + key() + "\r\n\r\n";
        if (!conn_.write_all(req)) {
            err = "write failed";
            return false;
        }
        auto deadline = Clock::now() + std::chrono::seconds(10);
        size_t end;
        while ((end = buf_.find("\r\n\r\n")) == std::string::npos) {
            if (!fill(200) || Clock::now() > deadline || buf_.size() > 65536) {
                err = "no answer to the WebSocket request";
                return false;
            }
        }
        std::string status = buf_.substr(0, buf_.find("\r\n"));
        buf_.erase(0, end + 4);
        if (status.rfind("HTTP/1.1 101", 0) != 0) {
            err = "WebSocket refused: " + status;
            return false;
        }
        return true;
    }

    bool send(const std::string& text) { return frame(1, text); }

    // 1: a message was read, 0: nothing within the timeout, -1: closed or broken.
    int read(std::string& out, int timeout_ms) {
        while (true) {
            int r = take_frame(out);
            if (r != 0) return r;
            size_t before = buf_.size();
            if (!fill(timeout_ms)) return -1;
            if (buf_.size() == before) return 0;
        }
    }

private:
    bool fill(int timeout_ms) {
        char tmp[16384];
        int n = conn_.read_some(tmp, sizeof tmp, timeout_ms);
        if (n < 0) return false;
        buf_.append(tmp, size_t(n));
        return true;
    }

    // Handles buffered frames: 1 with a complete message in out, 0 if more bytes are needed, -1 on close.
    int take_frame(std::string& out) {
        while (buf_.size() >= 2) {
            auto at = [&](size_t i) { return uint64_t((unsigned char)buf_[i]); };
            bool fin = at(0) & 0x80;
            int op = int(at(0) & 0x0F);
            if (at(1) & 0x80) return -1;  // servers must not mask
            uint64_t len = at(1) & 0x7F;
            size_t head = 2;
            if (len >= 126) {
                size_t n = len == 126 ? 2 : 8;
                if (buf_.size() < 2 + n) return 0;
                len = 0;
                for (size_t i = 0; i < n; i++) len = len << 8 | at(2 + i);
                head += n;
            }
            if (len > kMaxMessage || msg_.size() + len > kMaxMessage) return -1;
            if (buf_.size() < head + len) return 0;
            std::string payload = buf_.substr(head, size_t(len));
            buf_.erase(0, head + size_t(len));
            if (op == 8) return -1;
            if (op == 9 && !frame(10, payload)) return -1;
            if (op >= 8) continue;
            msg_ += payload;
            if (!fin) continue;
            out.swap(msg_);
            msg_.clear();
            return 1;
        }
        return 0;
    }

    bool frame(int op, const std::string& data) {
        std::string f(1, char(0x80 | op));
        size_t n = data.size();
        if (n < 126) {
            f += char(0x80 | n);
        } else if (n < 65536) {
            f += char(0x80 | 126);
            f += char(n >> 8);
            f += char(n & 0xFF);
        } else {
            return false;  // we never send anything that long
        }
        uint32_t r = rng_();
        char mask[4] = {char(r >> 24), char(r >> 16), char(r >> 8), char(r)};
        f.append(mask, 4);
        for (size_t i = 0; i < n; i++) f += char(data[i] ^ mask[i & 3]);
        return conn_.write_all(f);
    }

    // 16 random bytes in base64.
    std::string key() {
        static const char* abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string k;
        for (int i = 0; i < 21; i++) k += abc[rng_() & 63];
        return k + "AQgw"[rng_() & 3] + "==";
    }

    TlsConn conn_;
    std::string buf_, msg_;
    std::mt19937 rng_{std::random_device{}()};
};

std::string timestamp_now() {
    tm t = utc_time(time(nullptr));
    char buf[32];
    strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &t);
    return buf;
}

}  // namespace

bool parse_vote_event(const std::string& pubsub, twitch::Vote& v) {
    json j = json::parse(pubsub, nullptr, false);
    if (!j.is_object()) return false;
    const json& data = jobj(j, "data");
    v = {};
    if (const json& p = jobj(data, "poll"); !p.empty()) {
        v.kind = twitch::Vote::Poll;
        v.id = jstr(p, "poll_id");
        v.title = jstr(p, "title");
        v.state = twitch::vote_state(jstr(p, "status"));
        v.ends_at = now_seconds() + double(jnum(p, "remaining_duration_milliseconds")) / 1000;
        const json& set = jobj(p, "settings");
        if (const json& c = jobj(set, "channel_points_votes"); c.value("is_enabled", false)) v.points_per_vote = jnum(c, "cost");
        if (const json& c = jobj(set, "bits_votes"); c.value("is_enabled", false)) v.bits_per_vote = jnum(c, "cost");
        for (auto& c : jarr(p, "choices"))
            if (c.is_object())
                v.options.push_back({jstr(c, "choice_id"), jstr(c, "title"), "", jnum(jobj(c, "votes"), "total"),
                                     jnum(c, "total_voters"), false});
        long long best = 0;
        for (auto& o : v.options) best = std::max(best, o.amount);
        for (auto& o : v.options) o.winner = v.state == twitch::Vote::Ended && best > 0 && o.amount == best;
        return !v.id.empty();
    }
    if (const json& p = jobj(data, "event"); p.contains("outcomes")) {
        v.kind = twitch::Vote::Prediction;
        v.id = jstr(p, "id");
        v.title = jstr(p, "title");
        v.state = twitch::vote_state(jstr(p, "status"));
        // Measured against the server's own time, so a wrong local clock doesn't matter.
        v.ends_at = now_seconds() + double(jnum(p, "prediction_window_seconds")) +
                    twitch::parse_time(jstr(p, "created_at")) - twitch::parse_time(jstr(data, "timestamp"));
        std::string win = jstr(p, "winning_outcome_id");
        for (auto& o : jarr(p, "outcomes"))
            if (o.is_object())
                v.options.push_back({jstr(o, "id"), jstr(o, "title"), jstr(o, "color"), jnum(o, "total_points"),
                                     jnum(o, "total_users"), !win.empty() && jstr(o, "id") == win});
        return !v.id.empty();
    }
    return false;
}

void EventClient::start() {
    if (thread_.joinable()) return;
    stop_ = false;
    thread_ = std::thread([this] { run(); });
}

void EventClient::stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void EventClient::set_channels(const std::vector<std::string>& ids) {
    std::lock_guard lk(m_);
    want_ = ids;
}

void EventClient::run() {
    auto wait = [this](double seconds) {
        for (int i = 0; i < int(seconds * 10) && !stop_; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    };
    double backoff = 2;
    while (!stop_) {
        bool any;
        {
            std::lock_guard lk(m_);
            any = !want_.empty();
        }
        if (!any) {
            wait(0.5);
            continue;
        }
        double t0 = now_seconds();
        session();
        connected_ = false;
        backoff = now_seconds() - t0 > 60 ? 2 : std::min(backoff * 2, 120.0);
        wait(backoff);
    }
}

void EventClient::session() {
    WebSocket ws;
    std::string err;
    if (!ws.connect(std::string("/v1?clientId=") + twitch::kWebClientId, err)) {
        fprintf(stderr, "channel events: %s\n", err.c_str());
        return;
    }
    static const char* kTopics[] = {"polls.", "predictions-channel-v1."};
    std::map<std::string, std::vector<std::string>> joined;  // channel id -> its subscription ids
    std::map<std::string, std::string> channel_of;           // subscription id -> channel id
    bool welcomed = false;
    double keepalive = 15;
    auto last_rx = Clock::now();
    std::string text;

    while (!stop_) {
        if (welcomed) {
            std::vector<std::string> want;
            {
                std::lock_guard lk(m_);
                want = want_;
            }
            if (want.empty()) return;
            for (auto& id : want) {
                if (joined.count(id)) continue;
                for (const char* topic : kTopics) {
                    std::string sub = random_id();
                    json msg = {{"type", "subscribe"},
                                {"id", random_id()},
                                {"subscribe", {{"id", sub}, {"type", "pubsub"}, {"pubsub", {{"topic", topic + id}}}}},
                                {"timestamp", timestamp_now()}};
                    if (!ws.send(msg.dump())) return;
                    joined[id].push_back(sub);
                    channel_of[sub] = id;
                }
            }
            for (auto it = joined.begin(); it != joined.end();) {
                if (std::find(want.begin(), want.end(), it->first) != want.end()) {
                    ++it;
                    continue;
                }
                for (auto& sub : it->second) {
                    json msg = {{"type", "unsubscribe"},
                                {"id", random_id()},
                                {"unsubscribe", {{"id", sub}}},
                                {"timestamp", timestamp_now()}};
                    if (!ws.send(msg.dump())) return;
                    channel_of.erase(sub);
                }
                it = joined.erase(it);
            }
        }

        int r = ws.read(text, 200);
        if (r < 0) return;
        double idle = std::chrono::duration<double>(Clock::now() - last_rx).count();
        if (r == 0) {
            if (idle > keepalive * 2.5) return;
            continue;
        }
        last_rx = Clock::now();
        json j = json::parse(text, nullptr, false);
        if (!j.is_object()) continue;
        std::string type = jstr(j, "type");
        if (type == "welcome") {
            welcomed = true;
            connected_ = true;
            if (long long k = jnum(jobj(j, "welcome"), "keepaliveSec"); k > 0) keepalive = double(k);
            mq_.post([this] {
                if (on_connected) on_connected();
            });
        } else if (type == "reconnect") {
            return;
        } else if (type == "subscribeResponse") {
            if (jstr(jobj(j, "subscribeResponse"), "result") != "ok")
                fprintf(stderr, "channel events: subscription refused: %s\n", text.substr(0, 300).c_str());
        } else if (type == "notification") {
            const json& n = jobj(j, "notification");
            auto it = channel_of.find(jstr(jobj(n, "subscription"), "id"));
            twitch::Vote v;
            if (it == channel_of.end() || !parse_vote_event(jstr(n, "pubsub"), v)) continue;
            mq_.post([this, id = it->second, v = std::move(v)] {
                if (on_vote) on_vote(id, v);
            });
        }
    }
}
