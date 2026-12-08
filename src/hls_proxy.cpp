#include "hls_proxy.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <future>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "http.hpp"
#include "twitch.hpp"
#include "util.hpp"

namespace {

// Backup streams tried during ad breaks (all fetched in parallel; the best clean quality wins, ties go
// by this order). Same list as the TTV AB extension: a new token is a new viewer session, and Twitch
// often has no ad scheduled for it, even for "site" itself. "autoplay" on the Android platform is
// usually ad-free but only 360p.
struct BackupSource {
    const char* type;
    const char* platform;
};
const BackupSource kBackups[] = {
    {"site", "web"},     {"channel_home_live", "web"}, {"dashboard", "web"},
    {"embed", "web"},    {"popout", "web"},            {"mobile_web", "web"},
    {"autoplay", "android"}, {"picture-by-picture", "web"},
};
constexpr size_t kWindow = 20;            // segments kept in the served playlist
constexpr double kBackupTtl = 600;        // re-request backup tokens after this many seconds
constexpr double kBackupRetry = 3;        // wait this long before retrying a backup that failed to resolve
// A backup whose session got an ad gets a new session after this long (as TTV AB does: 15 s, then
// 30 s after 3 ads and 60 s after 5 in the same break).
double ad_retry_delay(int ads_seen) { return ads_seen >= 5 ? 60 : ads_seen >= 3 ? 30 : 15; }
constexpr int kPlaylistTimeout = 5;       // seconds; mpv is waiting on us, so don't hang on a slow request
constexpr int kTokenTimeout = 6;

// "720p60" -> 720, "chunked" (source) -> very large, "audio_only" -> 0.
int variant_height(const std::string& group) {
    if (group == "chunked") return 1 << 20;
    return std::atoi(group.c_str());
}

double parse_iso8601(const std::string& s) {
    int Y, M, D, h, m;
    double sec;
    if (sscanf(s.c_str(), "%d-%d-%dT%d:%d:%lf", &Y, &M, &D, &h, &m, &sec) != 6) return 0;
    tm t{};
    t.tm_year = Y - 1900;
    t.tm_mon = M - 1;
    t.tm_mday = D;
    t.tm_hour = h;
    t.tm_min = m;
    t.tm_sec = 0;
    return double(timegm(&t)) + sec;
}

std::string format_iso8601(double t) {
    time_t whole = time_t(t);
    tm g;
    gmtime_r(&whole, &g);
    char buf[64];
    int ms = int(std::lround((t - double(whole)) * 1000)) % 1000;
    snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", g.tm_year + 1900, g.tm_mon + 1, g.tm_mday,
             g.tm_hour, g.tm_min, g.tm_sec, ms);
    return buf;
}

std::string attr(const std::string& line, const char* key) {
    std::string k = std::string(key) + "=";
    size_t p = 0;
    // Match only whole attribute names (preceded by ':' or ',').
    while ((p = line.find(k, p)) != std::string::npos) {
        if (p > 0 && (line[p - 1] == ':' || line[p - 1] == ',')) break;
        p += k.size();
    }
    if (p == std::string::npos) return {};
    p += k.size();
    if (p < line.size() && line[p] == '"') {
        size_t e = line.find('"', p + 1);
        return line.substr(p + 1, e == std::string::npos ? std::string::npos : e - p - 1);
    }
    size_t e = line.find(',', p);
    return line.substr(p, e == std::string::npos ? std::string::npos : e - p);
}

bool send_all(int fd, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = ::send(fd, data.data() + off, data.size() - off, MSG_NOSIGNAL);
        if (n <= 0) return false;
        off += size_t(n);
    }
    return true;
}

}  // namespace

// ---------------------------------------------------------------- server

bool HlsProxy::start(std::string& err) {
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd_ < 0) {
        err = strerror(errno);
        return false;
    }
    int one = 1;
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;  // any free port
    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) < 0 || ::listen(listen_fd_, 16) < 0) {
        err = strerror(errno);
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    socklen_t len = sizeof a;
    getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&a), &len);
    port_ = ntohs(a.sin_port);
    stop_ = false;
    thread_ = std::thread([this] { loop(); });
    return true;
}

void HlsProxy::stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    // Request threads are detached; wait (briefly) for them to notice stop_ / aborted HTTP.
    for (int i = 0; i < 100 && active_ > 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (listen_fd_ >= 0) ::close(listen_fd_);
    listen_fd_ = -1;
}

std::string HlsProxy::set_stream(int slot, const std::string& login, const std::string& group,
                                 const std::string& url) {
    std::lock_guard lk(m_);
    auto& s = slots_[slot];
    if (!s) s = std::make_shared<Slot>();
    s->gen = ++gen_counter_;
    s->login = login;
    s->group = group;
    s->url = url;
    s->status = {};
    return "http://127.0.0.1:" + std::to_string(port_) + "/live/" + std::to_string(slot) + "/" +
           std::to_string(s->gen) + ".m3u8";
}

void HlsProxy::remove_stream(int slot) {
    std::lock_guard lk(m_);
    slots_.erase(slot);
}

HlsProxy::Status HlsProxy::status(int slot) const {
    std::lock_guard lk(m_);
    auto it = slots_.find(slot);
    return it == slots_.end() ? Status{} : it->second->status;
}

void HlsProxy::loop() {
    while (!stop_) {
        pollfd p{listen_fd_, POLLIN, 0};
        if (::poll(&p, 1, 200) <= 0) continue;
        int c = ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (c < 0) continue;
        active_++;
        std::thread([this, c] {
            handle(c);
            ::close(c);
            active_--;
        }).detach();
    }
}

void HlsProxy::handle(int fd) {
    timeval tv{3, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    std::string req;
    char buf[2048];
    while (req.find("\r\n\r\n") == std::string::npos && req.size() < 16384) {
        ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0) return;
        req.append(buf, size_t(n));
    }
    // "GET /live/<slot>/<gen>.m3u8 HTTP/1.1"
    std::string line = req.substr(0, req.find("\r\n"));
    auto parts = split(line, ' ');
    int slot = -1, gen = -1;
    if (parts.size() >= 2 && (parts[0] == "GET" || parts[0] == "HEAD") && parts[1].rfind("/live/", 0) == 0) {
        auto p = split(std::string_view(parts[1]).substr(6), '/');
        if (p.size() == 2) {
            slot = std::atoi(p[0].c_str());
            gen = std::atoi(p[1].c_str());
        }
    }

    bool found = false;
    std::string body = gen >= 0 ? playlist_for(slot, gen, found) : std::string();
    if (!found) {
        send_all(fd, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return;
    }
    if (body.empty()) {
        send_all(fd, "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return;
    }
    std::string head = "HTTP/1.1 200 OK\r\nContent-Type: application/vnd.apple.mpegurl\r\nCache-Control: no-cache\r\n"
                       "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n";
    send_all(fd, head + (parts[0] == "HEAD" ? std::string() : body));
}

// ---------------------------------------------------------------- playlist logic

std::string HlsProxy::playlist_for(int slot_id, int gen, bool& found) {
    std::shared_ptr<Slot> slot;
    {
        std::lock_guard lk(m_);
        auto it = slots_.find(slot_id);
        if (it == slots_.end() || it->second->gen != gen) return {};
        slot = it->second;
    }
    found = true;
    auto still_current = [&] {
        std::lock_guard lk(m_);
        auto it = slots_.find(slot_id);
        return it != slots_.end() && it->second == slot && slot->gen == gen;
    };

    std::lock_guard work(slot->work);
    State& st = slot->st;
    if (st.gen != gen) {
        std::lock_guard lk(m_);
        st = State{};
        st.gen = gen;
        st.login = slot->login;
        st.group = slot->group;
        st.primary = slot->url;
    }

    refresh(*slot);
    // At start-up (e.g. a pre-roll with no clean backup) there may be nothing to play yet: wait a bit.
    for (int i = 0; i < 25 && st.window.empty() && !stop_; i++) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!still_current()) return {};
        refresh(*slot);
    }
    if (st.window.empty()) return {};

    int target = st.target;
    for (auto& s : st.window) target = std::max(target, int(std::ceil(s.dur)));
    bool fmp4 = false;
    for (auto& s : st.window) fmp4 = fmp4 || !s.map.empty();
    std::string out = std::string("#EXTM3U\n#EXT-X-VERSION:") + (fmp4 ? "6" : "3") +
                      "\n#EXT-X-TARGETDURATION:" + std::to_string(target) +
                      "\n#EXT-X-MEDIA-SEQUENCE:" + std::to_string(st.window.front().seq) + "\n";
    char extinf[64];
    const std::string* map = nullptr;
    for (auto& s : st.window) {
        if (s.disc) out += "#EXT-X-DISCONTINUITY\n";
        // fMP4 streams: repeat the init segment whenever it changes (e.g. switching to a backup).
        if (!s.map.empty() && (!map || *map != s.map || s.disc)) out += "#EXT-X-MAP:URI=\"" + s.map + "\"\n";
        map = &s.map;
        if (s.pdt > 0) out += "#EXT-X-PROGRAM-DATE-TIME:" + format_iso8601(s.pdt) + "\n";
        snprintf(extinf, sizeof extinf, "#EXTINF:%.3f,live\n", s.dur);
        out += extinf;
        out += s.url + "\n";
    }
    return out;
}

HlsProxy::Playlist HlsProxy::fetch_media(const std::string& url) {
    Playlist pl;
    auto res = http_do({"GET", url, {}, {}, kPlaylistTimeout});
    if (!res.ok() || res.body.rfind("#EXTM3U", 0) != 0) return pl;
    pl.ok = true;

    std::string base = url.substr(0, url.find('?'));
    base = base.substr(0, base.rfind('/') + 1);
    struct Range {
        double start, end;
    };
    std::vector<Range> ads;
    // Ad markers, as matched by TTV AB (plus Twitch's "Amazon|..." ad segment titles).
    bool ad_markers = false;
    for (const char* m : {"stitched-ad", "X-TV-TWITCH-AD", "/adsquared/", "SCTE35-OUT", "EXT-X-CUE-OUT", "Amazon",
                          "\"MIDROLL\"", "\"midroll\""})
        ad_markers = ad_markers || res.body.find(m) != std::string::npos;

    auto absolute = [&](const std::string& u) { return u.rfind("http", 0) == 0 ? u : base + u; };
    Seg cur;
    std::string map;
    for (auto& raw : split(res.body, '\n')) {
        std::string line = trim(raw);
        if (line.empty()) continue;
        if (line.rfind("#EXT-X-TARGETDURATION:", 0) == 0) {
            pl.target = std::max(1, std::atoi(line.c_str() + 22));
        } else if (line.rfind("#EXT-X-DATERANGE:", 0) == 0) {
            std::string id = attr(line, "ID"), cls = attr(line, "CLASS");
            if (cls.rfind("twitch-stitched-ad", 0) == 0 || cls.rfind("twitch-ad", 0) == 0 ||
                id.rfind("stitched-ad-", 0) == 0) {
                double s = parse_iso8601(attr(line, "START-DATE"));
                std::string d = attr(line, "DURATION"), e = attr(line, "END-DATE");
                double end = !d.empty() ? s + std::atof(d.c_str()) : (!e.empty() ? parse_iso8601(e) : s + 3600);
                if (s > 0) ads.push_back({s, end});
            }
        } else if (line.rfind("#EXT-X-MAP:", 0) == 0) {
            std::string u = attr(line, "URI");
            map = u.empty() ? std::string() : absolute(u);
        } else if (line.rfind("#EXT-X-PROGRAM-DATE-TIME:", 0) == 0) {
            cur.pdt = parse_iso8601(line.substr(25));
        } else if (line == "#EXT-X-DISCONTINUITY") {
            cur.disc = true;
        } else if (line.rfind("#EXTINF:", 0) == 0) {
            cur.dur = std::atof(line.c_str() + 8);
            size_t comma = line.find(',');
            cur.title = comma == std::string::npos ? std::string() : line.substr(comma + 1);
        } else if (line[0] != '#') {
            cur.url = absolute(line);
            cur.map = map;
            pl.segs.push_back(std::move(cur));
            cur = Seg{};
        }
    }
    for (auto& s : pl.segs) {
        if (ad_markers && !s.title.empty() && s.title != "live") s.ad = true;
        if (s.url.find("/adsquared/") != std::string::npos) s.ad = true;
        for (auto& r : ads)
            if (s.pdt > 0 && s.pdt >= r.start - 0.01 && s.pdt < r.end) s.ad = true;
    }
    return pl;
}


void HlsProxy::append(State& st, const Playlist& pl, int src) {
    for (auto& s : pl.segs) {
        if (s.ad) continue;
        if (s.pdt > 0) {
            if (s.pdt <= st.last_pdt + 0.05) continue;  // already have this moment of the stream
        } else {
            if (!st.seen.insert(s.url).second) continue;
            if (st.seen.size() > 1000) st.seen.clear();
        }
        OutSeg o;
        o.seq = st.next_seq++;
        o.dur = s.dur;
        o.pdt = s.pdt;
        o.url = s.url;
        o.map = s.map;
        // Mark a discontinuity when switching sources or after a gap (skipped ad).
        bool gap = st.last_pdt > 0 && s.pdt > 0 && s.pdt - st.last_pdt > st.last_dur + 0.5;
        o.disc = st.last_src != -1 && (src != st.last_src || gap);
        st.window.push_back(std::move(o));
        if (s.pdt > 0) st.last_pdt = s.pdt;
        st.last_dur = s.dur;
        st.last_src = src;
    }
    while (st.window.size() > kWindow) st.window.pop_front();
}

HlsProxy::Backup HlsProxy::resolve_backup(const std::string& login, const std::string& group, const char* type,
                                          const char* platform) {
    Backup b;
    b.fetched_at = now_seconds();
    std::vector<twitch::StreamVariant> v;
    if (!twitch::fetch_stream_variants(login, v, b.error, type, platform, kTokenTimeout)) return b;
    // The same quality if this player type offers it, otherwise the best one that isn't higher than it
    // (or its lowest, if all are higher). Backups like "autoplay" usually only offer 360p.
    const twitch::StreamVariant* pick = nullptr;
    for (auto& var : v)
        if (var.group == group) pick = &var;
    bool audio = group == "audio_only";
    if (!pick) {
        int want = variant_height(group);
        for (auto& var : v) {  // sorted best first
            if ((var.group == "audio_only") != audio) continue;
            pick = &var;
            if (variant_height(var.group) <= want) break;
        }
    }
    if (!pick) {
        b.error = "no usable quality";
        return b;
    }
    b.url = pick->url;
    b.name = pick->name;
    b.group = pick->group;
    return b;
}

bool HlsProxy::fetch_backup(State& st, Playlist& out, std::string& type_used, std::string& name_used,
                            std::string& report) {
    struct Cand {
        std::string key;  // player type, or "debug"
        const char* platform;
    };
    std::vector<Cand> cands;
    if (st.login.empty()) {
        // Debug streams have no channel: TV_DEBUG_HLS_BACKUP names a media playlist to use as the backup.
        const char* dbg = getenv("TV_DEBUG_HLS_BACKUP");
        if (!dbg || !*dbg) return false;
        Backup& b = st.backups["debug"];
        b.url = dbg;
        const char* nm = getenv("TV_DEBUG_HLS_BACKUP_NAME");
        b.name = nm && *nm ? nm : "debug";
        b.fetched_at = now_seconds();
        cands.push_back({"debug", ""});
    } else {
        for (auto& k : kBackups) cands.push_back({k.type, k.platform});
    }
    // Among equally good backups, stay on the one used last: switching sources costs a hiccup.
    std::stable_partition(cands.begin(), cands.end(), [&](const Cand& c) { return c.key == st.preferred_backup; });

    struct Result {
        Backup b;
        Playlist pl;
    };
    std::vector<std::future<Result>> futs;
    double now = now_seconds();
    for (auto& c : cands) {
        Backup cur = st.backups[c.key];
        bool is_debug = c.key == "debug";
        bool stale = !is_debug && (cur.url.empty() ? now - cur.fetched_at > kBackupRetry
                                                   : now - cur.fetched_at > kBackupTtl);
        futs.push_back(std::async(std::launch::async, [cur, key = c.key, platform = c.platform, stale, is_debug,
                                                       login = st.login, group = st.group]() {
            Result r;
            r.b = stale ? resolve_backup(login, group, key.c_str(), platform) : cur;
            if (r.b.url.empty()) return r;
            r.pl = fetch_media(r.b.url);
            if (!r.pl.ok && !is_debug) {
                // Probably an expired token: resolve again next time (right away if this one was old).
                r.b.url.clear();
                r.b.error = "playlist request failed";
                if (!stale) r.b.fetched_at = 0;
            }
            return r;
        }));
    }

    bool found = false;
    int best_h = -1;  // pick the highest quality clean backup (ties: the order above)
    for (size_t i = 0; i < cands.size(); i++) {
        Result r = futs[i].get();
        std::string label = cands[i].key + (std::string(cands[i].platform) == "android" ? "/android" : "");
        if (!report.empty()) report += ", ";
        if (r.b.url.empty()) {
            report += label + ": " + (r.b.error.empty() ? std::string("unavailable") : r.b.error.substr(0, 80));
        } else if (r.pl.segs.empty()) {
            report += label + ": empty";
        } else if (r.pl.newest_is_ad()) {
            report += label + ": has ads";
            // Ads are per viewer session: get a new one for this player type a bit later.
            if (cands[i].key != "debug") {
                int seen = ++st.ads_seen[cands[i].key];
                r.b.url.clear();
                r.b.error = "had ads, new session pending";
                r.b.fetched_at = now_seconds() - kBackupRetry + ad_retry_delay(seen);
            }
        } else {
            report += label + ": clean " + r.b.name;
            int h = variant_height(r.b.group);
            if (!found || h > best_h) {
                found = true;
                best_h = h;
                st.preferred_backup = cands[i].key;
                type_used = cands[i].key;
                name_used = r.b.name;
                out = std::move(r.pl);
            }
        }
        st.backups[cands[i].key] = std::move(r.b);
    }
    return found;
}

void HlsProxy::refresh(Slot& slot) {
    State& st = slot.st;
    Playlist prim = fetch_media(st.primary);
    if (!prim.ok) return;
    st.target = prim.target;

    bool in_ad = prim.newest_is_ad();
    bool on_backup = false;
    std::string type, name, report;
    append(st, prim, 0);  // content that came before the ad (or all of it, if no ad)
    if (in_ad) {
        Playlist backup;
        if (fetch_backup(st, backup, type, name, report)) {
            append(st, backup, 1);
            on_backup = true;
        }
    }

    // Log ad breaks (once per change) so a failing backup can be diagnosed from the terminal.
    const char* who = st.login.empty() ? "debug" : st.login.c_str();
    if (in_ad) {
        std::string choice = on_backup ? type + " " + name : "none";
        if (!st.was_in_ad || choice != st.last_choice)
            fprintf(stderr, "[adblock] %s: %s, %s [%s]\n", who, st.was_in_ad ? "still in ad break" : "ad break",
                    on_backup ? ("playing backup " + choice).c_str() : "no ad-free backup, holding",
                    report.c_str());
        st.last_choice = choice;
    } else if (st.was_in_ad) {
        fprintf(stderr, "[adblock] %s: ad break over, back to the main stream\n", who);
        st.last_choice.clear();
        st.ads_seen.clear();
    }
    st.was_in_ad = in_ad;

    std::lock_guard lk(m_);
    if (slot.gen != st.gen) return;
    if (in_ad && !slot.status.in_ad) slot.status.ads_blocked++;
    slot.status.in_ad = in_ad;
    slot.status.on_backup = on_backup;
    slot.status.backup_type = type;
    slot.status.backup_name = name;
}
