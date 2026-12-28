#include "hls_proxy.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ctime>
#include <future>
#include <random>

#include "http.hpp"
#include "twitch.hpp"
#include "util.hpp"

namespace {

constexpr size_t kWindow = 20;            // segments kept in the served playlist
constexpr double kBackupTtl = 1200;       // renew warm backups this old (only while the stream has no ad)
constexpr double kBackupRetry = 3;        // wait this long before retrying a backup that failed to resolve
constexpr double kWarmInterval = 30;      // check the warm backups this often while the stream has no ad
// A backup whose session got an ad gets a new session after this long (as TTV AB does: 15 s, then
// 30 s after 3 ads and 60 s after 5 in the same break), +-40% so the backups don't all retry at the same
// moment: in a long break, sessions requested early keep their ads for minutes while ones requested later
// are often clean, so a steady trickle of new sessions finds one sooner.
double ad_retry_delay(int ads_seen) {
    thread_local std::mt19937 rng{std::random_device{}()};
    double base = ads_seen >= 5 ? 60 : ads_seen >= 3 ? 30 : 15;
    return base * std::uniform_real_distribution<double>(0.6, 1.4)(rng);
}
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
    return double(utc_mktime(&t)) + sec;
}

std::string format_iso8601(double t) {
    time_t whole = time_t(t);
    tm g = utc_time(whole);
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

// "[adblock] ..." lines go to stderr and, with the local time, to adblock.log in the config folder, so an
// ad break that went wrong can be looked at afterwards (there is no console on Windows). The log is
// started over as adblock.old.log once it passes 2 MB.
void adlog(const char* fmt, ...) {
    static std::mutex m;
    char msg[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    time_t t = time(nullptr);
    tm lt{};
#ifdef _WIN32
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", &lt);
    std::lock_guard lk(m);
    fprintf(stderr, "[adblock] %s\n", msg);
    static std::string path = config_dir() + "/adblock.log";
    std::error_code ec;
    if (std::filesystem::file_size(fs_path(path), ec) > (2u << 20) && !ec)
        std::filesystem::rename(fs_path(path), fs_path(config_dir() + "/adblock.old.log"), ec);
    std::ofstream f(fs_path(path), std::ios::app);
    if (f) f << stamp << ' ' << msg << '\n';
}

bool send_all(sock_t fd, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        long n = sock_send(fd, data.data() + off, data.size() - off);
        if (n <= 0) return false;
        off += size_t(n);
    }
    return true;
}

}  // namespace

// Backup streams tried during ad breaks (all fetched in parallel; the best clean quality wins, ties go
// by this order). Same list as the TTV AB extension: each one is a new signed-out viewer session, and
// Twitch often has no ad scheduled for it, even for "site" itself. "autoplay" on the Android platform is
// usually ad-free but only 360p. The "site" streams of Twitch's iOS, Android and PS5 apps and the Android
// "mobile_web" (mobile feed) stream are TTV AB's later additions for breaks where the others get ads.
const std::vector<HlsProxy::BackupSource>& HlsProxy::backup_sources() {
    static const std::vector<BackupSource> v = [] {
        std::vector<BackupSource> out;
        for (auto [type, platform] : std::initializer_list<std::pair<const char*, const char*>>{
                 {"site", "web"}, {"channel_home_live", "web"}, {"dashboard", "web"}, {"embed", "web"},
                 {"popout", "web"}, {"mobile_web", "web"}, {"site", "ios"}, {"site", "android"},
                 {"site", "ps5"}, {"mobile_web", "android"}, {"autoplay", "android"},
                 {"picture-by-picture", "web"}}) {
            std::string key = type;
            // "autoplay" is always the Android one; other non-web platforms are named in the key.
            if (std::string(platform) != "web" && key != "autoplay") key += std::string("/") + platform;
            out.push_back({key, type, platform});
        }
        return out;
    }();
    return v;
}

// ---------------------------------------------------------------- server

bool HlsProxy::start(std::string& err) {
    listen_fd_ = sock_open(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ == kNoSocket) {
        err = sock_error();
        return false;
    }
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;  // any free port
    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) < 0 || ::listen(listen_fd_, 16) < 0) {
        err = sock_error();
        sock_close(listen_fd_);
        listen_fd_ = kNoSocket;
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
    if (listen_fd_ != kNoSocket) sock_close(listen_fd_);
    listen_fd_ = kNoSocket;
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
        if (sock_poll(&p, 1, 200) <= 0) continue;
        sock_t c = sock_accept(listen_fd_);
        if (c == kNoSocket) continue;
        active_++;
        std::thread([this, c] {
            handle(c);
            sock_close(c);
            active_--;
        }).detach();
    }
}

void HlsProxy::handle(sock_t fd) {
    sock_set_timeout(fd, 3000);
    std::string req;
    char buf[2048];
    while (req.find("\r\n\r\n") == std::string::npos && req.size() < 16384) {
        long n = sock_recv(fd, buf, sizeof buf);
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

    refresh(slot);
    // At start-up (e.g. a pre-roll with no clean backup) there may be nothing to play yet: wait a bit.
    for (int i = 0; i < 25 && st.window.empty() && !stop_; i++) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!still_current()) return {};
        refresh(slot);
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
                if (pl.roll.empty()) pl.roll = attr(line, "X-TV-TWITCH-AD-ROLL-TYPE");
                if (pl.pod_secs == 0) pl.pod_secs = std::atof(attr(line, "X-TV-TWITCH-AD-POD-FILLED-DURATION").c_str());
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
    // A new device id per backup: each is a separate signed-out viewer, so the ads Twitch has given our
    // main stream (or another backup) are not tied to it.
    if (!twitch::fetch_stream_variants(login, v, b.error, type, platform, kTokenTimeout, twitch::random_device_id()))
        return b;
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
        std::string key;  // "embed", "site/ios", ..., or "debug"
        const char* type;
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
        cands.push_back({"debug", "", ""});
    } else {
        for (auto& k : backup_sources()) cands.push_back({k.key, k.type, k.platform});
    }
    // Among equally good backups, stay on the one used last: switching sources costs a hiccup.
    std::stable_partition(cands.begin(), cands.end(), [&](const Cand& c) { return c.key == st.preferred_backup; });

    struct Result {
        Backup b;
        Playlist pl;
        bool fresh = false;  // requested just now, during the break
    };
    std::vector<std::future<Result>> futs;
    double now = now_seconds();
    for (auto& c : cands) {
        Backup cur = st.backups[c.key];
        bool is_debug = c.key == "debug";
        // A working backup is kept for the whole break, however old: a new one would likely get ads of its
        // own. Only a missing one (failed, or dropped for having ads) is requested again.
        bool stale = !is_debug && cur.url.empty() && now - cur.fetched_at > kBackupRetry;
        futs.push_back(std::async(std::launch::async, [cur, type = c.type, platform = c.platform, stale, is_debug,
                                                       login = st.login, group = st.group]() {
            Result r;
            r.b = stale ? resolve_backup(login, group, type, platform) : cur;
            r.fresh = stale;
            if (r.b.url.empty()) return r;
            r.pl = fetch_media(r.b.url);
            if (!r.pl.ok && !is_debug) {
                // Probably an expired token: resolve again next time (right away if this one was old).
                r.b.url.clear();
                r.b.error = "playlist request failed";
                if (!stale) r.b.fetched_at = -1e9;
            }
            return r;
        }));
    }

    bool found = false;
    int best_h = -1;  // pick the highest quality clean backup (ties: the order above)
    for (size_t i = 0; i < cands.size(); i++) {
        Result r = futs[i].get();
        const std::string& label = cands[i].key;
        if (!report.empty()) report += ", ";
        if (r.b.url.empty()) {
            report += label + ": " + (r.b.error.empty() ? std::string("unavailable") : r.b.error.substr(0, 80));
        } else if (r.pl.segs.empty()) {
            report += label + ": empty";
        } else if (r.pl.newest_is_ad()) {
            report += label + (r.fresh ? ": has ads (new)" : ": has ads");
            // Ads are per viewer session: get a new one for this player type a bit later.
            if (cands[i].key != "debug") {
                int seen = ++st.ads_seen[cands[i].key];
                r.b.url.clear();
                r.b.error = "had ads, new session pending";
                r.b.fetched_at = now_seconds() - kBackupRetry + ad_retry_delay(seen);
            }
        } else {
            r.b.had_ads = false;
            report += label + (r.fresh ? ": clean (new) " : ": clean ") + r.b.name;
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

void HlsProxy::refresh(const std::shared_ptr<Slot>& slot_ptr) {
    Slot& slot = *slot_ptr;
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
        if (!st.was_in_ad) {
            st.ad_started = now_seconds();
            st.ad_secs = 0;
            adlog("%s: ad break started (%s, %.0f s announced)", who, prim.roll.empty() ? "unknown type" : prim.roll.c_str(),
                  prim.pod_secs);
        }
        st.ad_secs = std::max(st.ad_secs, prim.pod_secs);
        if (!st.was_in_ad || choice != st.last_choice)
            adlog("%s: %.0f s in: %s [%s]", who, now_seconds() - st.ad_started,
                  on_backup ? ("playing backup " + choice).c_str() : "no ad-free backup, holding", report.c_str());
        st.last_choice = choice;
    } else if (st.was_in_ad) {
        adlog("%s: ad break over after %.0f s, back to the main stream", who, now_seconds() - st.ad_started);
        st.last_choice.clear();
        st.ads_seen.clear();
        // Backups dropped for having ads were waiting out a retry delay meant for the break: open them
        // again now, so they are ready before the next one.
        for (auto& [key, b] : st.backups)
            if (b.url.empty()) b.fetched_at = -1e9;
        st.last_warm = -1e9;
    }
    st.was_in_ad = in_ad;

    // Between ad breaks, keep the backups open and fresh in the background, so they exist before the
    // next break starts.
    if (!in_ad && !st.login.empty() && !st.warming && now_seconds() - st.last_warm > kWarmInterval) {
        st.warming = true;
        st.last_warm = now_seconds();
        warm_backups(slot_ptr);
    }

    std::lock_guard lk(m_);
    if (slot.gen != st.gen) return;
    if (in_ad && !slot.status.in_ad) slot.status.ads_blocked++;
    slot.status.in_ad = in_ad;
    slot.status.on_backup = on_backup;
    slot.status.backup_type = type;
    slot.status.backup_name = name;
    slot.status.ad_started = st.ad_started;
    slot.status.ad_secs = in_ad ? st.ad_secs : 0;
}

// Resolves and checks the backups on a thread of its own: the caller holds the slot's work lock and mpv
// is waiting for its playlist, so this returns at once. The results are merged in when they arrive.
void HlsProxy::warm_backups(const std::shared_ptr<Slot>& slot) {
    State& st = slot->st;
    int gen = st.gen;
    std::string login = st.login, group = st.group;
    auto snapshot = st.backups;
    active_++;
    std::thread([this, slot, gen, login, group, snapshot = std::move(snapshot)]() mutable {
        auto& sources = backup_sources();
        std::vector<std::future<Backup>> futs;
        double now = now_seconds();
        for (auto& src : sources) {
            Backup cur = snapshot[src.key];
            bool renew = cur.url.empty() ? now - cur.fetched_at > kBackupRetry : now - cur.fetched_at > kBackupTtl;
            futs.push_back(std::async(std::launch::async, [this, cur, renew, src, login, group]() {
                if (stop_) return cur;
                Backup b = renew ? resolve_backup(login, group, src.type, src.platform) : cur;
                if (b.url.empty()) return b;
                Playlist pl = fetch_media(b.url);
                if (!pl.ok) {
                    b.url.clear();
                    b.error = "playlist request failed";
                    if (!renew) b.fetched_at = -1e9; // probably expired: resolve again next time
                } else {
                    b.had_ads = pl.newest_is_ad();  // e.g. its own pre-roll; it usually ends on its own
                }
                return b;
            }));
        }
        std::vector<Backup> got;
        for (auto& f : futs) got.push_back(f.get());

        std::lock_guard work(slot->work);
        State& st = slot->st;
        if (st.gen == gen) {
            for (size_t i = 0; i < sources.size(); i++) {
                // Skip any that an ad break's own handling changed meanwhile.
                Backup& cur = st.backups[sources[i].key];
                const Backup& old = snapshot[sources[i].key];
                if (cur.url == old.url && cur.fetched_at == old.fetched_at) cur = std::move(got[i]);
            }
            int ready = 0, with_ads = 0;
            for (auto& src : sources) {
                const Backup& b = st.backups[src.key];
                if (!b.url.empty()) (b.had_ads ? with_ads : ready)++;
            }
            if (ready != st.warm_ready || with_ads != st.warm_ads) {
                adlog("%s: %d of %zu backups ready ahead of ad breaks%s", login.c_str(), ready, sources.size(),
                      with_ads ? (" (" + std::to_string(with_ads) + " showing their own ad)").c_str() : "");
                st.warm_ready = ready;
                st.warm_ads = with_ads;
            }
            st.warming = false;
            st.last_warm = now_seconds();
        }
        active_--;
    }).detach();
}
