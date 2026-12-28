#pragma once
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>

#include "net.hpp"
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Local HTTP server that serves mpv a rewritten Twitch media playlist with ad segments removed.
//
// During an ad break the real playlist only has ad segments, so the proxy fills the gap with segments
// from a "backup" playlist: the same stream requested as a different player type ("embed", "popout",
// "autoplay" on the Android platform, ...) by a separate signed-out viewer, which Twitch often serves
// without stitched ads, sometimes only at a lower quality (the same trick the TTV ad-block browser
// extensions use). A backup requested during an ad break usually gets ads of its own, so backups are
// opened while the stream is still clean and kept warm in the background. All backups are checked in
// parallel. Segments are de-duplicated by their program date-time, so the video continues without
// repeats or jumps. If no backup is clean, the ad segments are just dropped and the stream waits until
// the content resumes.
//
// Several streams can be served at once (one "slot" per video view); each request runs on its own
// thread so one stream's slow ad-break handling never stalls another.
// Only the small playlist goes through the proxy; mpv downloads the video segments straight from Twitch.
class HlsProxy {
public:
    ~HlsProxy() { stop(); }
    bool start(std::string& err);
    void stop();

    // Point a slot at a stream. Returns the local URL to give mpv.
    std::string set_stream(int slot, const std::string& login, const std::string& group,
                           const std::string& playlist_url);
    void remove_stream(int slot);

    struct Status {
        bool in_ad = false;      // the real stream is currently showing an ad
        bool on_backup = false;  // ...and we're covering it with a backup stream
        std::string backup_type;  // e.g. "autoplay"
        std::string backup_name;  // quality of the backup, e.g. "360p30"
        int ads_blocked = 0;
        double ad_started = 0;    // when this ad break began (now_seconds() clock)
        double ad_secs = 0;       // how long Twitch says the break lasts; 0 if it didn't say
    };
    Status status(int slot) const;

private:
    struct Seg {
        double pdt = 0, dur = 0;
        std::string url, title, map;  // map: fMP4 init segment (EXT-X-MAP), if any
        bool ad = false, disc = false;
    };
    struct Playlist {
        bool ok = false;
        int target = 2;
        std::string roll;       // ad roll type, e.g. "MIDROLL" (for the log)
        double pod_secs = 0;    // length Twitch gives for the ad break (for the log)
        std::vector<Seg> segs;
        bool newest_is_ad() const { return !segs.empty() && segs.back().ad; }
    };
    struct OutSeg {
        long long seq;
        double dur, pdt;
        std::string url, map;
        bool disc;
    };
    struct Backup {
        std::string url, name, group;
        // When the URL was resolved (or last failed to resolve). now_seconds() counts from app start, so
        // "never" must be far in the past, not 0.
        double fetched_at = -1e9;
        std::string error;
        bool had_ads = false;   // its playlist showed ads the last time it was checked
    };
    struct BackupSource {
        std::string key;  // "embed", "site/ios", ...
        const char* type;
        const char* platform;
    };
    struct State {
        int gen = -1;
        std::string login, group, primary;
        std::deque<OutSeg> window;
        long long next_seq = 0;
        double last_pdt = 0, last_dur = 0;
        int last_src = -1;  // 0 primary, 1 backup
        int target = 2;
        std::unordered_set<std::string> seen;  // fallback when segments carry no date-time
        std::unordered_map<std::string, Backup> backups;  // backup key -> media playlist URL
        std::string preferred_backup;
        bool was_in_ad = false;
        std::unordered_map<std::string, int> ads_seen;  // backup key -> sessions with ads this break
        std::string last_choice;  // for logging changes only
        bool warming = false;     // a background warm-up of the backups is running
        double last_warm = -1e9;  // never (see Backup::fetched_at)
        int warm_ready = -1, warm_ads = -1;  // for logging changes only
        double ad_started = 0;               // when the current ad break began
        double ad_secs = 0;                  // its announced length (the longest seen during it)
    };
    struct Slot {
        std::mutex work;  // serializes playlist building for this slot; guards `st`
        State st;
        // guarded by HlsProxy::m_
        int gen = 0;
        std::string login, group, url;
        Status status;
    };

    void loop();
    void handle(sock_t fd);
    std::string playlist_for(int slot, int gen, bool& found);
    void refresh(const std::shared_ptr<Slot>& s);
    bool fetch_backup(State& st, Playlist& out, std::string& type, std::string& name, std::string& report);
    void warm_backups(const std::shared_ptr<Slot>& slot);
    static void append(State& st, const Playlist& pl, int src);
    static Playlist fetch_media(const std::string& url);
    static Backup resolve_backup(const std::string& login, const std::string& group, const char* type,
                                 const char* platform);
    static const std::vector<BackupSource>& backup_sources();

    sock_t listen_fd_ = kNoSocket;
    int port_ = 0;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<int> active_{0};
    int gen_counter_ = 0;

    mutable std::mutex m_;
    std::unordered_map<int, std::shared_ptr<Slot>> slots_;
};
