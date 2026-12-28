// Chat: IRC message handling, emote resolution, layout and drawing.
#include "app.hpp"

#include "imgui_internal.h"

#include <algorithm>
#include <fstream>
#include <cstdio>
#include <cstring>
#include <ctime>

#include <nlohmann/json.hpp>

#include "emoji.hpp"
#include "http.hpp"
#include "util.hpp"

using json = nlohmann::json;

namespace {

// While scrolled up, history may grow past the limit so the view doesn't jump.
size_t hard_cap(int history) { return (size_t)std::max(history * 3, 3000); }
constexpr ImU32 kFirstMsgCol = IM_COL32(90, 220, 150, 255);
constexpr ImU32 kRewardCol = IM_COL32(185, 135, 255, 255);

time_t parse_ts(const std::string& ms_tag) {
    return ms_tag.empty() ? time(nullptr) : time_t(std::atoll(ms_tag.c_str()) / 1000);
}

std::string format_ts(time_t t, int fmt) {
    tm lt = local_time(t);
    char buf[24];
    strftime(buf, sizeof buf, fmt == 1 ? "%H:%M:%S" : fmt == 2 ? "%I:%M %p" : "%H:%M", &lt);
    return buf;
}

// "a, b c" -> {"a", "b", "c"} lowercased
std::vector<std::string> word_list(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s + ",") {
        if (c == ',' || c == ' ' || c == '\n') {
            if (!cur.empty()) out.push_back(to_lower(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    return out;
}

// Cut to at most n bytes without splitting a UTF-8 sequence.
std::string utf8_truncate(const std::string& s, size_t n) {
    if (s.size() <= n) return s;
    size_t cut = n;
    while (cut > 0 && (s[cut] & 0xC0) == 0x80) cut--;
    return s.substr(0, cut) + "...";
}

bool is_link(std::string_view w) {
    return istarts_with(w, "http://") || istarts_with(w, "https://") || (istarts_with(w, "www.") && w.size() > 6);
}

// 7TV emote list -> name map
EmoteMap parse_7tv(const json& emotes, const char* provider) {
    EmoteMap out;
    if (!emotes.is_array()) return out;
    for (auto& e : emotes) {
        if (!e.is_object() || !e.contains("data") || !e["data"].is_object()) continue;
        auto& data = e["data"];
        if (!data.contains("host") || !data["host"].is_object()) continue;
        auto& host = data["host"];
        auto em = std::make_shared<Emote>();
        em->name = e.value("name", std::string());
        em->provider = provider;
        std::string base = host.value("url", std::string());
        if (em->name.empty() || base.empty()) continue;
        if (base.rfind("//", 0) == 0) base = "https:" + base;
        std::string file = "2x.webp";
        bool has_2x = false;
        for (auto& f : host.value("files", json::array())) {
            std::string n = f.value("name", std::string());
            if (n == "1x.webp") {
                em->hint_w = f.value("width", 0);
                em->hint_h = f.value("height", 0);
            }
            if (n == "2x.webp") has_2x = true;
        }
        if (!has_2x) file = "1x.webp";
        em->url = base + "/" + file;
        int flags = e.value("flags", 0);
        int dflags = data.value("flags", 0);
        em->zero_width = (flags & 1) || (dflags & 256);
        out[em->name] = em;
    }
    return out;
}


// BetterTTV emote list -> map. Modifier "emotes" (c!, h!, ...) are text effects, not images: skipped.
void add_bttv(EmoteMap& out, const json& list, const char* provider) {
    static const char* kZeroWidth[] = {"SoSnowy", "IceCold", "SantaHat", "TopHat", "ReinDeer", "CandyCane", "cvMask", "cvHazmat"};
    if (!list.is_array()) return;
    for (auto& e : list) {
        if (!e.is_object() || e.value("modifier", false)) continue;
        std::string id = e.value("id", std::string()), code = e.value("code", std::string());
        if (id.empty() || code.empty()) continue;
        auto em = std::make_shared<Emote>();
        em->name = code;
        em->provider = provider;
        em->url = "https://cdn.betterttv.net/emote/" + id + "/2x.webp";
        em->hint_w = em->hint_h = 28;
        for (const char* z : kZeroWidth)
            if (code == z) em->zero_width = true;
        out[code] = em;
    }
}

// FrankerFaceZ sets -> map. `only` limits it to those set ids (the global default sets).
void add_ffz(EmoteMap& out, const json& sets, const std::vector<std::string>& only, const char* provider) {
    if (!sets.is_object()) return;
    for (auto& [sid, set] : sets.items()) {
        if (!only.empty() && std::find(only.begin(), only.end(), sid) == only.end()) continue;
        if (!set.is_object()) continue;
        for (auto& e : set.value("emoticons", json::array())) {
            if (!e.is_object()) continue;
            bool modifier = e.value("modifier", false);
            if (modifier && e.value("modifier_flags", 0) != 0) continue;  // effects like ffzWide: not drawable
            std::string name = e.value("name", std::string());
            auto pick = [](const json& urls) -> std::string {
                if (!urls.is_object()) return {};
                for (const char* k : {"2", "1", "4"})
                    if (urls.contains(k) && urls[k].is_string()) return urls[k].get<std::string>();
                return {};
            };
            std::string url = pick(e.contains("animated") ? e["animated"] : json());
            if (url.empty()) url = pick(e.contains("urls") ? e["urls"] : json());
            if (name.empty() || url.empty()) continue;
            if (url.rfind("//", 0) == 0) url = "https:" + url;
            auto em = std::make_shared<Emote>();
            em->name = name;
            em->provider = provider;
            em->url = url;
            em->hint_w = e.value("width", 28);
            em->hint_h = e.value("height", 28);
            em->zero_width = modifier;
            out[name] = em;
        }
    }
}

bool get_json(const std::string& url, const char* what, json& out) {
    auto res = http_get(url);
    if (!res.ok()) {
        if (res.status != 404) fprintf(stderr, "%s: %s\n", what, res.describe().c_str());
        return false;
    }
    out = json::parse(res.body, nullptr, false);
    return !out.is_discarded();
}
}  // namespace

// ================================================================ emote sources

namespace {
std::unordered_map<std::string, EmotePtr> badge_map(const std::vector<twitch::Badge>& list) {
    std::unordered_map<std::string, EmotePtr> out;
    for (auto& b : list) {
        if (b.url.empty()) continue;
        auto e = std::make_shared<Emote>();
        e->name = b.title.empty() ? b.set_id : b.title;
        e->provider = "Twitch Badge";
        e->url = b.url;
        e->hint_w = e->hint_h = 18;
        out[b.set_id + "/" + b.version] = e;
    }
    return out;
}
}  // namespace

void App::load_global_emotes() {
    pool_.submit([this] {
        auto stv = std::make_shared<EmoteMap>(), bttv = std::make_shared<EmoteMap>(), ffz = std::make_shared<EmoteMap>();
        json j;
        if (get_json("https://7tv.io/v3/emote-sets/global", "7tv global", j) && j.is_object())
            *stv = parse_7tv(j.value("emotes", json::array()), "7TV Global");
        if (get_json("https://api.betterttv.net/3/cached/emotes/global", "bttv global", j)) add_bttv(*bttv, j, "BTTV Global");
        if (get_json("https://api.frankerfacez.com/v1/set/global", "ffz global", j) && j.is_object()) {
            std::vector<std::string> sets;
            for (auto& id : j.value("default_sets", json::array()))
                if (id.is_number()) sets.push_back(std::to_string(id.get<long long>()));
            add_ffz(*ffz, j.value("sets", json::object()), sets, "FFZ Global");
        }
        mq_.post([this, stv, bttv, ffz] {
            stv_global_ = std::move(*stv);
            bttv_global_ = std::move(*bttv);
            ffz_global_ = std::move(*ffz);
            emote_gen_++;
            for (auto& [ch, r] : rooms_) rebuild_all_segments(*r);
        });
    });
}

void App::load_channel_emotes(ChatRoom& room, const std::string& twitch_id) {
    if (twitch_id.empty() || room.emotes_for == twitch_id) return;
    room.emotes_for = twitch_id;
    std::string channel = room.channel;
    auto a = auth();
    pool_.submit([this, twitch_id, channel, a] {
        auto stv = std::make_shared<EmoteMap>(), bttv = std::make_shared<EmoteMap>(), ffz = std::make_shared<EmoteMap>();
        std::vector<twitch::Badge> blist;
        std::string berr;
        if (!getenv("TV_DEBUG_BADGES") && !twitch::fetch_badges(a, twitch_id, blist, berr))
            fprintf(stderr, "channel badges: %s\n", berr.c_str());
        auto badges = std::make_shared<std::unordered_map<std::string, EmotePtr>>(badge_map(blist));
        json j;
        if (get_json("https://7tv.io/v3/users/twitch/" + twitch_id, "7tv channel", j) && j.is_object() &&
            j.contains("emote_set") && j["emote_set"].is_object())
            *stv = parse_7tv(j["emote_set"].value("emotes", json::array()), "7TV Channel");
        if (get_json("https://api.betterttv.net/3/cached/users/twitch/" + twitch_id, "bttv channel", j) && j.is_object()) {
            add_bttv(*bttv, j.value("channelEmotes", json::array()), "BTTV Channel");
            add_bttv(*bttv, j.value("sharedEmotes", json::array()), "BTTV Channel");
        }
        if (get_json("https://api.frankerfacez.com/v1/room/id/" + twitch_id, "ffz channel", j) && j.is_object())
            add_ffz(*ffz, j.value("sets", json::object()), {}, "FFZ Channel");
        mq_.post([this, stv, bttv, ffz, badges, twitch_id, channel] {
            ChatRoom* r = room_for(channel);
            if (!r || r->emotes_for != twitch_id) return;  // room closed meanwhile
            r->stv = std::move(*stv);
            r->bttv = std::move(*bttv);
            r->ffz = std::move(*ffz);
            r->tw_badges = std::move(*badges);
            for (auto& m : r->messages) resolve_badges(*r, m);
            emote_gen_++;
            std::string summary;
            const std::pair<size_t, const char*> counts[] = {{r->stv.size(), "7TV"}, {r->bttv.size(), "BTTV"}, {r->ffz.size(), "FFZ"}};
            for (auto [n, name] : counts)
                if (n) summary += (summary.empty() ? "" : ", ") + std::to_string(n) + " " + name;
            if (!summary.empty()) add_system(*r, "Loaded channel emotes: " + summary);
            rebuild_all_segments(*r);
        });
    });
}

// ---------------------------------------------------------------- 7TV badges

void App::want_badge(ChatMessage& m) {
    if (m.user_id.empty() || !std::all_of(m.user_id.begin(), m.user_id.end(), ::isdigit)) return;
    auto it = user_badge_.find(m.user_id);
    if (it != user_badge_.end()) {
        m.badge = it->second;
        touch(m.badge);
        return;
    }
    user_badge_[m.user_id];  // placeholder (nullptr) until the lookup answers
    badge_queue_.push_back(m.user_id);
    // Very busy chats can outrun the lookups: forget the oldest, they're asked for again when they next talk.
    if (badge_queue_.size() > 500) {
        for (size_t i = 0; i < 100; i++) user_badge_.erase(badge_queue_[i]);
        badge_queue_.erase(badge_queue_.begin(), badge_queue_.begin() + 100);
    }
}

// Asks 7TV about up to 50 new chatters per request (aliased GraphQL fields), at most once a second.
void App::pump_badge_lookups() {
    double now = now_seconds();
    if (badge_inflight_ || badge_queue_.empty() || now < badge_next_) return;
    size_t n = std::min<size_t>(badge_queue_.size(), 50);
    std::vector<std::string> ids(badge_queue_.begin(), badge_queue_.begin() + n);
    badge_queue_.erase(badge_queue_.begin(), badge_queue_.begin() + n);
    badge_inflight_ = true;

    std::string q = "{ users {";
    for (auto& id : ids)
        q += " u" + id + ": userByConnection(platform: TWITCH, platformId: \"" + id +
             "\") { style { activeBadge { id name images { url mime scale frameCount } } } }";
    q += " } }";
    std::string body = json{{"query", q}}.dump();

    pool_.submit([this, ids, body] {
        auto res = http_do({"POST", "https://7tv.io/v4/gql", {"Content-Type: application/json"}, body, 20});
        struct Found { std::string uid, badge_id, name, url; };
        auto found = std::make_shared<std::vector<Found>>();
        bool ok = res.ok();
        json j = ok ? json::parse(res.body, nullptr, false) : json();
        if (ok && j.is_object() && j.contains("data") && j["data"].is_object() && j["data"].contains("users") &&
            j["data"]["users"].is_object()) {
            for (auto& [key, u] : j["data"]["users"].items()) {
                if (!u.is_object() || !u.contains("style") || !u["style"].is_object()) continue;
                const json& b = u["style"].contains("activeBadge") ? u["style"]["activeBadge"] : json();
                if (!b.is_object()) continue;
                // Prefer the 2x WebP, animated if there is one.
                std::string url;
                int best = -1;
                for (auto& img : b.value("images", json::array())) {
                    if (img.value("mime", std::string()) != "image/webp") continue;
                    int score = (img.value("scale", 0) == 2 ? 1000 : 0) + img.value("frameCount", 1);
                    if (score > best) {
                        best = score;
                        url = img.value("url", std::string());
                    }
                }
                if (!url.empty()) found->push_back({key.substr(1), b.value("id", std::string()), b.value("name", std::string()), url});
            }
        } else {
            fprintf(stderr, "7tv badges: %s\n", res.describe().c_str());
            ok = false;
        }
        mq_.post([this, ids, found, ok] {
            badge_inflight_ = false;
            badge_next_ = now_seconds() + (ok ? 1.0 : 30.0);
            if (!ok) {
                for (auto& id : ids) user_badge_.erase(id);  // ask again when they next talk
                return;
            }
            if (found->empty()) return;
            std::unordered_map<std::string, EmotePtr> got;
            for (auto& f : *found) {
                auto& e = badges_[f.badge_id.empty() ? f.url : f.badge_id];
                if (!e) {
                    e = std::make_shared<Emote>();
                    e->name = f.name;
                    e->provider = "7TV Badge";
                    e->url = f.url;
                    e->hint_w = e->hint_h = 18;
                }
                user_badge_[f.uid] = e;
                got[f.uid] = e;
            }
            for (auto& [ch, r] : rooms_)
                for (auto& m : r->messages)
                    if (auto it = got.find(m.user_id); it != got.end() && !m.badge) {
                        m.badge = it->second;
                        touch(m.badge);
                        m.lk_width = -1;  // re-layout with the badge
                    }
        });
    });
}

void App::touch(const EmotePtr& e) {
    if (e && !e->img) e->img = images_.get(e->url);
}

std::vector<const EmoteMap*> App::emote_maps(const ChatRoom& r) const {
    // Channel sets win over global ones; within each, 7TV > BTTV > FFZ.
    std::vector<const EmoteMap*> out;
    for (int pass = 0; pass < 2; pass++) {
        if (cfg_.emotes_7tv) out.push_back(pass ? &stv_global_ : &r.stv);
        if (cfg_.emotes_bttv) out.push_back(pass ? &bttv_global_ : &r.bttv);
        if (cfg_.emotes_ffz) out.push_back(pass ? &ffz_global_ : &r.ffz);
    }
    return out;
}

EmotePtr App::lookup_emote(const ChatRoom& r, const std::string& word) const {
    for (const EmoteMap* map : emote_maps(r))
        if (auto it = map->find(word); it != map->end()) return it->second;
    return nullptr;
}

bool App::is_ignored(const std::string& login) const {
    if (login.empty() || cfg_.ignored_users.empty()) return false;
    auto list = word_list(cfg_.ignored_users);
    return std::find(list.begin(), list.end(), to_lower(login)) != list.end();
}

// ---------------------------------------------------------------- Twitch badges

void App::resolve_badges(const ChatRoom& r, ChatMessage& m) {
    m.tw_badges.clear();
    m.tw_badge_sets.clear();
    for (auto& b : split(m.badges_tag, ',')) {
        if (b.empty()) continue;
        EmotePtr e;
        if (auto it = r.tw_badges.find(b); it != r.tw_badges.end())
            e = it->second;
        else if (auto it = tw_badges_global_.find(b); it != tw_badges_global_.end())
            e = it->second;
        if (!e) continue;
        touch(e);
        m.tw_badges.push_back(e);
        m.tw_badge_sets.push_back(b.substr(0, b.find('/')));
    }
}


void App::load_twitch_badges_global() {
    tw_global_inflight_ = true;
    auto a = auth();
    // TV_DEBUG_BADGES=file.json: [{"set_id","version","title","url"}...] instead of asking Twitch.
    std::string debug_file = getenv("TV_DEBUG_BADGES") ? getenv("TV_DEBUG_BADGES") : "";
    pool_.submit([this, a, debug_file] {
        std::vector<twitch::Badge> list;
        std::string err;
        bool ok;
        if (!debug_file.empty()) {
            std::ifstream f(debug_file);
            json j = json::parse(f, nullptr, false);
            ok = j.is_array();
            if (ok)
                for (auto& b : j)
                    list.push_back({b.value("set_id", std::string()), b.value("version", std::string()),
                                    b.value("title", std::string()), b.value("url", std::string())});
        } else {
            ok = twitch::fetch_badges(a, "", list, err);
        }
        if (!ok) fprintf(stderr, "twitch badges: %s\n", err.c_str());
        auto map = std::make_shared<std::unordered_map<std::string, EmotePtr>>(badge_map(list));
        mq_.post([this, ok, map] {
            tw_global_inflight_ = false;
            if (!ok) {
                tw_global_retry_ = now_seconds() + 60;
                return;
            }
            tw_global_loaded_ = true;
            tw_badges_global_ = std::move(*map);
            for (auto& [ch, r] : rooms_)
                for (auto& m : r->messages) {
                    resolve_badges(*r, m);
                    m.lk_width = -1;
                }
        });
    });
}

EmotePtr App::twitch_emote(const std::string& id, const std::string& name) {
    auto& e = twitch_emotes_[id];
    if (!e) {
        e = std::make_shared<Emote>();
        e->name = name;
        e->provider = "Twitch";
        e->url = "https://static-cdn.jtvnw.net/emoticons/v2/" + id + "/default/dark/2.0";
        e->hint_w = e->hint_h = 28;
    }
    return e;
}

EmotePtr App::emoji_emote(const std::string& text, const std::string& code) {
    auto& e = emoji_[code];
    if (!e) {
        e = std::make_shared<Emote>();
        e->name = text;
        e->provider = "Emoji";
        e->url = twemoji_url(code);
        e->hint_w = e->hint_h = 72;
    }
    return e;
}

// ================================================================ message building

void App::add_words(ChatRoom& r, ChatMessage& m, std::string_view text, bool& first) {
    size_t i = 0;
    while (i < text.size()) {
        size_t sp = text.find(' ', i);
        if (sp == std::string_view::npos) sp = text.size();
        std::string word(text.substr(i, sp - i));
        i = sp + 1;
        if (word.empty()) continue;

        if (add_cheer(r, m, word)) {
            // done
        } else if (EmotePtr e = lookup_emote(r, word)) {
            touch(e);
            if (e->zero_width && !m.segs.empty() && m.segs.back().kind == Seg::EmoteK) {
                m.segs.back().overlays.push_back(e);
                continue;
            }
            Seg s;
            s.kind = Seg::EmoteK;
            s.text = word;
            s.emote = e;
            m.segs.push_back(std::move(s));
        } else if (is_link(word)) {
            Seg s;
            s.kind = Seg::Link;
            s.text = word;
            m.segs.push_back(std::move(s));
        } else if (!cfg_.emoji_images) {
            Seg s;
            s.text = word;
            m.segs.push_back(std::move(s));
        } else {
            bool first_piece = true;
            for (auto& p : split_emoji(word)) {
                Seg s;
                s.space_before = first_piece;
                s.text = p.text;
                if (p.emoji) {
                    s.kind = Seg::EmoteK;
                    s.emote = emoji_emote(p.text, p.code);
                    touch(s.emote);
                }
                m.segs.push_back(std::move(s));
                first_piece = false;
            }
        }
        first = false;
    }
}

void App::build_segments(ChatRoom& r, ChatMessage& m) {
    m.segs.clear();
    m.lk_width = -1;  // force relayout
    bool first = true;

    struct Range {
        size_t s, e;
        std::string id;
    };
    std::vector<Range> ranges;
    if (!m.emotes_tag.empty()) {
        for (auto& part : split(m.emotes_tag, '/')) {
            size_t colon = part.find(':');
            if (colon == std::string::npos) continue;
            std::string id = part.substr(0, colon);
            for (auto& span : split(std::string_view(part).substr(colon + 1), ',')) {
                size_t dash = span.find('-');
                if (dash == std::string::npos) continue;
                ranges.push_back({(size_t)std::atol(span.c_str()), (size_t)std::atol(span.c_str() + dash + 1), id});
            }
        }
        std::sort(ranges.begin(), ranges.end(), [](auto& a, auto& b) { return a.s < b.s; });
    }

    if (ranges.empty()) {
        add_words(r, m, m.text, first);
        return;
    }

    // Twitch emote positions are code point indices.
    std::vector<size_t> offs;
    const char* p = m.text.data();
    const char* end = p + m.text.size();
    while (p < end) {
        offs.push_back(size_t(p - m.text.data()));
        utf8_decode(p, end);
    }
    offs.push_back(m.text.size());
    size_t ncp = offs.size() - 1;

    size_t pos = 0;  // byte offset
    std::string_view text = m.text;
    for (auto& rg : ranges) {
        if (rg.s > rg.e || rg.e >= ncp || offs[rg.s] < pos) continue;
        add_words(r, m, text.substr(pos, offs[rg.s] - pos), first);
        Seg s;
        s.kind = Seg::EmoteK;
        s.text = std::string(text.substr(offs[rg.s], offs[rg.e + 1] - offs[rg.s]));
        s.emote = twitch_emote(rg.id, s.text);
        touch(s.emote);
        m.segs.push_back(std::move(s));
        first = false;
        pos = offs[rg.e + 1];
    }
    add_words(r, m, text.substr(pos), first);
}

void App::rebuild_all_segments(ChatRoom& r) {
    for (auto& m : r.messages) {
        if (!m.text.empty()) build_segments(r, m);
        m.lk_width = -1;
    }
}

ImU32 App::user_color(const std::string& login, const std::string& tag) const {
    static const ImU32 palette[] = {
        IM_COL32(255, 0, 0, 255),    IM_COL32(0, 0, 255, 255),    IM_COL32(0, 128, 0, 255),
        IM_COL32(178, 34, 34, 255),  IM_COL32(255, 127, 80, 255), IM_COL32(154, 205, 50, 255),
        IM_COL32(255, 69, 0, 255),   IM_COL32(46, 139, 87, 255),  IM_COL32(218, 165, 32, 255),
        IM_COL32(210, 105, 30, 255), IM_COL32(95, 158, 160, 255), IM_COL32(30, 144, 255, 255),
        IM_COL32(255, 105, 180, 255), IM_COL32(138, 43, 226, 255), IM_COL32(0, 255, 127, 255)};
    ImVec4 c;
    unsigned r, g, b;
    if (tag.size() == 7 && tag[0] == '#' && sscanf(tag.c_str() + 1, "%02x%02x%02x", &r, &g, &b) == 3) {
        c = ImVec4(r / 255.f, g / 255.f, b / 255.f, 1);
    } else {
        size_t h = std::hash<std::string>{}(login);
        c = ImGui::ColorConvertU32ToFloat4(palette[h % (sizeof palette / sizeof palette[0])]);
    }
    // Keep names readable on a dark background.
    float lum = 0.299f * c.x + 0.587f * c.y + 0.114f * c.z;
    if (lum < 0.5f) {
        float t = (0.5f - lum) / 0.5f * 0.7f;
        c.x += (1 - c.x) * t;
        c.y += (1 - c.y) * t;
        c.z += (1 - c.z) * t;
    }
    return ImGui::ColorConvertFloat4ToU32(c);
}

void App::add_message(ChatRoom& r, ChatMessage&& m) {
    if (!m.login.empty()) {
        auto& rc = r.chatters;
        auto it = std::find(rc.begin(), rc.end(), m.display_name);
        if (it != rc.end()) rc.erase(it);
        rc.push_front(m.display_name);
        if (rc.size() > 300) rc.pop_back();
    }
    r.messages.push_back(std::move(m));
    // Rooms that aren't on screen are trimmed here; the visible one is trimmed while drawing.
    size_t cap = &r == active_room() ? hard_cap(cfg_.chat_history) : (size_t)cfg_.chat_history;
    while (r.messages.size() > cap) r.messages.pop_front();
}

void App::add_system(ChatRoom& r, const std::string& text) {
    ChatMessage m;
    m.system_text = text;
    m.ts = parse_ts("");
    add_message(r, std::move(m));
}

void App::on_irc(const IrcMessage& msg) {
    const std::string& cmd = msg.command;
    std::string target = msg.param(0);
    ChatRoom* r = target.size() > 1 && target[0] == '#' ? room_for(target.substr(1)) : nullptr;

    if (cmd == "PRIVMSG" || cmd == "USERNOTICE") {
        if (!r) return;
        ChatMessage m;
        m.id = msg.tag("id");
        m.login = cmd == "USERNOTICE" ? msg.tag("login") : msg.nick();
        m.display_name = msg.tag("display-name");
        if (m.display_name.empty()) m.display_name = m.login;
        m.text = msg.param(1);
        if (cmd == "USERNOTICE") {
            m.system_text = msg.tag("system-msg");
            if (m.text.empty()) m.login.clear();  // system line only
        }
        if (m.text.rfind("\x01" "ACTION ", 0) == 0) {
            m.action = true;
            m.text = m.text.substr(8);
            if (!m.text.empty() && m.text.back() == '\x01') m.text.pop_back();
        }
        m.emotes_tag = msg.tag("emotes");
        if (is_ignored(m.login)) return;
        m.user_id = msg.tag("user-id");
        m.badges_tag = msg.tag("badges");
        for (auto& bi : split(msg.tag("badge-info"), ','))
            if (bi.rfind("subscriber/", 0) == 0) m.sub_months = bi.substr(11);
        resolve_badges(*r, m);
        m.first_msg = msg.tag("first-msg") == "1";
        m.bits = std::atoll(msg.tag("bits").c_str());
        m.reward_id = msg.tag("custom-reward-id");
        if (m.reward_id.empty() && msg.tag("msg-id") == "highlighted-message") m.reward_id = "highlighted-message";
        resolve_reward(*r, m);
        if (!m.login.empty()) want_badge(m);
        m.color = user_color(m.login, msg.tag("color"));
        m.name_text = m.action ? m.display_name : m.display_name + ":";
        m.ts = parse_ts(msg.tag("tmi-sent-ts"));
        std::string rp = msg.tag("reply-parent-display-name");
        if (!rp.empty())
            m.reply_text = "Replying to @" + rp + ": " + utf8_truncate(msg.tag("reply-parent-msg-body"), 80);
        if (m.login != cfg_.login) {
            std::string lt = to_lower(m.text);
            if (cfg_.highlight_mentions && !cfg_.login.empty() && lt.find(cfg_.login) != std::string::npos)
                m.highlight = true;
            for (auto& w : word_list(cfg_.highlight_words))
                if (lt.find(w) != std::string::npos) m.highlight = true;
        }
        if (!m.text.empty()) build_segments(*r, m);
        add_message(*r, std::move(m));
    } else if (cmd == "NOTICE") {
        std::string text = msg.param(1);
        if (ChatRoom* to = r ? r : active_room()) add_system(*to, text);
        if (text.find("Login authentication failed") != std::string::npos ||
            text.find("Improperly formatted auth") != std::string::npos) {
            if (!reauth_tried_) {
                reauth_tried_ = true;
                check_auth(false);
            } else {
                auth_error_ = "Chat login failed. Please sign in again.";
            }
        }
    } else if (cmd == "CLEARCHAT") {
        if (!r) return;
        std::string user = msg.param(1);
        if (user.empty()) {
            add_system(*r, "Chat was cleared by a moderator");
            return;
        }
        for (auto& m : r->messages)
            if (m.login == user) m.deleted = true;
        std::string dur = msg.tag("ban-duration");
        add_system(*r, dur.empty() ? user + " has been banned" : user + " was timed out for " + dur + "s");
    } else if (cmd == "CLEARMSG") {
        if (!r) return;
        std::string id = msg.tag("target-msg-id");
        for (auto& m : r->messages)
            if (m.id == id) m.deleted = true;
    } else if (cmd == "ROOMSTATE") {
        if (!r) return;
        std::string rid = msg.tag("room-id");
        if (!rid.empty() && rid != r->channel_id) {
            r->channel_id = rid;
            load_channel_emotes(*r, rid);
        }
    } else if (cmd == "USERSTATE" || cmd == "GLOBALUSERSTATE") {
        if (!msg.tag("display-name").empty()) self_display_ = msg.tag("display-name");
        self_color_tag_ = msg.tag("color");
        if (cmd == "USERSTATE" && r) self_badges_[r->channel] = msg.tag("badges");
    } else if (cmd == "JOIN") {
        if (r) add_system(*r, "Joined " + target);
    }
}

void App::send_chat() {
    std::string text = trim(input_);
    input_[0] = 0;
    sugg_.clear();
    sugg_word_.clear();
    cur_word_.clear();
    sugg_applied_.clear();
    ChatRoom* r = active_room();
    if (text.empty() || !r || (cfg_.login.empty() && !debug_input_)) return;
    chat_.send_message(r->channel, text);

    // Twitch doesn't echo our own messages back: show it locally.
    ChatMessage m;
    m.login = cfg_.login.empty() ? "you" : cfg_.login;
    m.display_name = self_display_.empty() ? m.login : self_display_;
    m.text = text;
    if (m.text.rfind("/me ", 0) == 0) {
        m.action = true;
        m.text = m.text.substr(4);
    } else if (m.text[0] == '/' || m.text[0] == '.') {
        return;  // a command; let Twitch's NOTICE speak for itself
    }
    m.color = user_color(m.login, self_color_tag_);
    m.user_id = cfg_.user_id;
    want_badge(m);
    if (auto it = self_badges_.find(r->channel); it != self_badges_.end()) {
        m.badges_tag = it->second;
        resolve_badges(*r, m);
    }
    m.name_text = m.action ? m.display_name : m.display_name + ":";
    m.ts = parse_ts("");
    build_segments(*r, m);
    add_message(*r, std::move(m));
    r->scroll_to_bottom = true;
}

void App::insert_into_input(const std::string& text) {
    size_t len = strlen(input_);
    if (len && input_[len - 1] != ' ' && len + 1 < sizeof input_) input_[len++] = ' ';
    snprintf(input_ + len, sizeof input_ - len, "%s", text.c_str());
    focus_input_ = true;
    clear_selection_ = true;
}

// ================================================================ layout

void App::layout_message(ChatMessage& m, float width, float emote_h) {
    m.items.clear();
    m.lk_pending = false;
    ImFont* font = ImGui::GetFont();
    float fs = ImGui::GetFontSize();
    float text_h = ImGui::GetTextLineHeight();
    float space_w = ImGui::CalcTextSize(" ").x;
    float line_gap = 2.0f;

    float x = 0, y = 0, line_h = text_h;
    size_t line_start = 0;

    auto finish_line = [&] {
        for (size_t k = line_start; k < m.items.size(); k++) m.items[k].pos.y = y + (line_h - m.items[k].size.y) * 0.5f;
        y += line_h + line_gap;
        x = 0;
        line_h = text_h;
        line_start = m.items.size();
    };
    auto place = [&](LayoutItem it, bool space) {
        float sp = (space && x > 0) ? space_w : 0;
        if (x > 0 && x + sp + it.size.x > width) {
            finish_line();
            sp = 0;
        }
        it.pos.x = x + sp;
        x += sp + it.size.x;
        line_h = std::max(line_h, it.size.y);
        m.items.push_back(it);
    };
    auto place_text = [&](LayoutItem::Kind kind, const std::string& s, ImU32 col, bool space, int seg) {
        const char* b = s.data();
        const char* e = b + s.size();
        ImVec2 sz = ImGui::CalcTextSize(b, e);
        if (sz.x <= width) {
            place({kind, {}, ImVec2(sz.x, text_h), col, b, e, seg}, space);
            return;
        }
        // Longer than a whole line: break it up.
        bool first = true;
        while (b < e) {
            float sp = (first && space && x > 0) ? space_w : 0;
            float avail = width - x - sp;
            if (avail < fs * 2 && x > 0) {
                finish_line();
                sp = 0;
                avail = width;
            }
            const char* wrap = font->CalcWordWrapPosition(fs, b, e, avail);
            if (wrap <= b) wrap = b + utf8_len((unsigned char)*b);
            float w = ImGui::CalcTextSize(b, wrap).x;
            place({kind, {}, ImVec2(w, text_h), col, b, wrap, seg}, first && space);
            b = wrap;
            first = false;
        }
    };

    ImU32 text_col = m.deleted ? IM_COL32(140, 140, 140, 140) : IM_COL32(230, 230, 235, 255);
    ImU32 dim = IM_COL32(130, 130, 140, 255);

    if (cfg_.show_timestamps) m.timestamp = format_ts(m.ts, cfg_.timestamp_format);
    if (m.first_msg && cfg_.show_first_msg) {
        static const std::string kFirst = "First-time chat";
        place_text(LayoutItem::Text, kFirst, kFirstMsgCol, false, -1);
        finish_line();
    }
    if (!m.reward_text.empty()) {
        place_text(LayoutItem::Text, m.reward_text, kRewardCol, false, -1);
        finish_line();
    }
    if (!m.reply_text.empty() && cfg_.show_replies) {
        place_text(LayoutItem::Text, m.reply_text, dim, false, -1);
        finish_line();
    }
    if (!m.system_text.empty()) {
        if (cfg_.show_timestamps) place_text(LayoutItem::Text, m.timestamp, dim, false, -1);
        place_text(LayoutItem::Text, m.system_text, IM_COL32(175, 160, 210, 255), true, -1);
        if (!m.login.empty()) finish_line();
    }
    if (!m.login.empty()) {
        if (cfg_.show_timestamps) place_text(LayoutItem::Text, m.timestamp, dim, false, -1);
        auto place_badge = [&](const EmotePtr& b, int idx) {
            if (!b || (b->img && b->img->state == Image::State::Failed)) return;
            if (!b->img || !b->img->ready()) m.lk_pending = true;
            place({LayoutItem::Badge, {}, ImVec2(text_h, text_h), 0, nullptr, nullptr, idx}, x > 0);
        };
        if (cfg_.twitch_badges)
            for (int i = 0; i < (int)m.tw_badges.size(); i++) place_badge(m.tw_badges[i], i);
        if (cfg_.stv_badges) place_badge(m.badge, -1);
        place_text(LayoutItem::Name, m.name_text, m.deleted ? text_col : m.color, x > 0, -1);
        ImU32 body_col = m.action && !m.deleted ? m.color : text_col;
        for (int i = 0; i < (int)m.segs.size(); i++) {
            Seg& s = m.segs[i];
            if (s.kind == Seg::EmoteK) {
                Emote& e = *s.emote;
                Image* img = e.img.get();
                if (img && img->state == Image::State::Failed) {
                    place_text(LayoutItem::Text, s.text, body_col, s.space_before, i);
                    continue;
                }
                float iw = img && img->ready() ? img->width : e.hint_w;
                float ih = img && img->ready() ? img->height : e.hint_h;
                if (!img || !img->ready()) m.lk_pending = true;
                float h = e.provider == "Emoji" ? text_h * 1.15f : emote_h;
                float w = (iw > 0 && ih > 0) ? h * iw / ih : h;
                for (auto& o : s.overlays) {
                    Image* oi = o->img.get();
                    if (!oi || !oi->ready()) m.lk_pending = true;
                    float ow = oi && oi->ready() ? h * oi->width / std::max(1, oi->height)
                                                 : (o->hint_h ? h * o->hint_w / o->hint_h : h);
                    w = std::max(w, ow);
                }
                place({LayoutItem::Image, {}, ImVec2(w, h), 0, nullptr, nullptr, i}, s.space_before);
            } else {
                place_text(s.kind == Seg::Link ? LayoutItem::Link : LayoutItem::Text, s.text,
                           s.kind == Seg::Link ? IM_COL32(150, 120, 255, 255) : s.col && !m.deleted ? s.col : body_col,
                           s.space_before, i);
            }
        }
    }
    finish_line();
    m.height = std::max(0.0f, y - line_gap);
}

void App::draw_emote(const Emote& e, ImVec2 a, ImVec2 b, double t) {
    if (!e.img || !e.img->ready()) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float h = b.y - a.y;
    float w = h * e.img->width / std::max(1, e.img->height);
    float cx = (a.x + b.x) * 0.5f;
    dl->AddImage(e.img->frame(cfg_.animate_emotes ? t : 0), ImVec2(cx - w * 0.5f, a.y), ImVec2(cx + w * 0.5f, b.y));
    if (e.img->animated() && cfg_.animate_emotes) any_anim_visible_ = true;
}

void App::emote_tooltip(const Emote& e, double t) {
    ImGui::BeginTooltip();
    if (e.img && e.img->ready()) {
        float h = std::max(56.0f, (float)e.img->height) * cfg_.ui_scale;
        float w = h * e.img->width / std::max(1, e.img->height);
        ImGui::Image(e.img->frame(t), ImVec2(w, h));
    }
    ImGui::TextUnformatted(e.name.c_str());
    ImGui::TextDisabled("%s", e.provider.c_str());
    ImGui::EndTooltip();
}

void App::draw_message(ChatMessage& m, ImVec2 origin, float width, double t, int index) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    float fs = ImGui::GetFontSize();
    ImVec2 msg_b = origin + ImVec2(width, m.height);

    if (m.highlight) dl->AddRectFilled(origin - ImVec2(4, 1), msg_b + ImVec2(4, 1), IM_COL32(150, 40, 60, 90));
    if (m.first_msg && cfg_.show_first_msg) {
        dl->AddRectFilled(origin - ImVec2(4, 1), msg_b + ImVec2(4, 1), IM_COL32(40, 140, 100, 55));
        dl->AddRectFilled(origin - ImVec2(5, 1), ImVec2(origin.x - 3, msg_b.y + 1), kFirstMsgCol);
    }
    if (m.login.empty() || !m.system_text.empty() || !m.reward_text.empty())
        dl->AddRectFilled(origin - ImVec2(5, 1), ImVec2(origin.x - 3, msg_b.y + 1), IM_COL32(145, 70, 255, 200));

    bool win_hovered = ImGui::IsWindowHovered();
    for (auto& it : m.items) {
        ImVec2 a = origin + it.pos, b = a + it.size;
        bool hov = win_hovered && ImGui::IsMouseHoveringRect(a, b);
        switch (it.kind) {
        case LayoutItem::Text:
            dl->AddText(font, fs, a, it.col, it.b, it.e);
            break;
        case LayoutItem::Name:
            dl->AddText(font, fs, a, it.col, it.b, it.e);
            if (hov) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) insert_into_input("@" + m.display_name + " ");
            }
            break;
        case LayoutItem::Badge: {
            const Emote& e = it.seg >= 0 ? *m.tw_badges[it.seg] : *m.badge;
            draw_emote(e, a, b, t);
            if (hov) {
                ImGui::BeginTooltip();
                if (e.img && e.img->ready()) ImGui::Image(e.img->frame(t), ImVec2(54, 54) * cfg_.ui_scale);
                ImGui::TextUnformatted(e.name.c_str());
                if (it.seg >= 0 && m.tw_badge_sets[it.seg] == "subscriber" && !m.sub_months.empty())
                    ImGui::Text("Subscribed for %s months", m.sub_months.c_str());
                ImGui::TextDisabled("%s", it.seg >= 0 ? "Twitch badge" : "7TV badge");
                ImGui::EndTooltip();
            }
            break;
        }
        case LayoutItem::Link:
            dl->AddText(font, fs, a, it.col, it.b, it.e);
            if (hov) {
                dl->AddLine(ImVec2(a.x, b.y - 1), ImVec2(b.x, b.y - 1), it.col);
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                std::string url = m.segs[it.seg].text;
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                    open_url(istarts_with(url, "http") ? url : "https://" + url);
                ImGui::SetTooltip("%s", url.c_str());
            }
            break;
        case LayoutItem::Image: {
            Seg& s = m.segs[it.seg];
            if (m.deleted) {
                dl->AddRectFilled(a, b, IM_COL32(80, 80, 80, 120), 3);
                break;
            }
            draw_emote(*s.emote, a, b, t);
            for (auto& o : s.overlays) draw_emote(*o, a, b, t);
            if (hov) {
                if (s.overlays.empty()) {
                    emote_tooltip(*s.emote, t);
                } else {
                    ImGui::BeginTooltip();
                    ImGui::TextUnformatted(s.emote->name.c_str());
                    for (auto& o : s.overlays) ImGui::TextDisabled("+ %s", o->name.c_str());
                    ImGui::EndTooltip();
                }
            }
            break;
        }
        }
    }

    if (win_hovered && ImGui::IsMouseHoveringRect(origin, msg_b) && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        context_msg_ = index;
        ImGui::OpenPopup("##msgctx");
    }
}

// ================================================================ panel

void App::draw_chat() {
    float s = cfg_.ui_scale;
    ChatRoom* room = active_room();

    // One tab per open stream; the tabs follow (and set) the focused view.
    std::vector<StreamView*> tabs;
    for (auto& v : views_)
        if (!v->channel.empty() &&
            std::none_of(tabs.begin(), tabs.end(), [&](StreamView* t) { return t->channel == v->channel; }))
            tabs.push_back(v.get());
    if (tabs.size() > 1) {
        if (!find_view(chat_view_id_)) chat_view_id_ = active_id_;
        if (chat_view_id_ != last_tab_active_) {
            tab_sync_ = 2;
            last_tab_active_ = chat_view_id_;
        }
        if (ImGui::BeginTabBar("##rooms", ImGuiTabBarFlags_FittingPolicyScroll)) {
            for (StreamView* v : tabs) {
                std::string label = shown_name(v->channel) + "###tab" + std::to_string(v->id);
                ImGuiTabItemFlags f = (tab_sync_ > 0 && v->id == chat_view_id_) ? ImGuiTabItemFlags_SetSelected : 0;
                if (ImGui::BeginTabItem(label.c_str(), nullptr, f)) {
                    if (tab_sync_ == 0 && v->id != chat_view_id_) {
                        if (cfg_.chat_tab_focuses_stream) set_active(v->id);
                        chat_view_id_ = v->id;
                        last_tab_active_ = chat_view_id_;
                    }
                    ImGui::EndTabItem();
                }
            }
            ImGui::EndTabBar();
        }
        if (tab_sync_ > 0) tab_sync_--;
        room = active_room();
        ImGui::TextDisabled("%s", chat_status_.c_str());
    } else {
        ImGui::TextColored(ImVec4(0.57f, 0.27f, 1.0f, 1), "%s", room ? ("#" + shown_name(room->channel)).c_str() : "Chat");
        ImGui::SameLine();
        ImGui::TextDisabled("%s", chat_status_.c_str());
    }
    ImGui::Separator();
    if (room) draw_votes(*room);

    float input_h = ImGui::GetFrameHeightWithSpacing() + 4 * s;
    any_anim_visible_ = false;

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, cfg_.chat_spacing * s));
    ImGui::BeginChild("##messages", ImVec2(0, -input_h), 0);
    ImGui::PushFont(nullptr, cfg_.chat_font_size);

    float width = ImGui::GetContentRegionAvail().x - 6 * s;
    float emote_h = cfg_.emote_height * s;
    float fs = ImGui::GetFontSize();
    int gen = images_.generation();
    double t = now_seconds();
    bool at_bottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f;
    // A poll or prediction appearing above makes this list shorter: keep following the newest message.
    float list_h = ImGui::GetWindowHeight();
    if (chat_at_bottom_ && list_h != chat_list_h_) at_bottom = true;
    chat_list_h_ = list_h;
    chat_at_bottom_ = at_bottom;

    if (room) {
        auto& msgs = room->messages;
        // Trim history only while following the bottom, so the view doesn't jump.
        size_t cap = at_bottom ? (size_t)cfg_.chat_history : hard_cap(cfg_.chat_history);
        while (msgs.size() > cap) msgs.pop_front();

        for (int i = 0; i < (int)msgs.size(); i++) {
            ChatMessage& m = msgs[i];
            if (m.deleted && !cfg_.show_deleted) continue;
            if (m.lk_cfg != chat_cfg_gen_) {
                m.lk_cfg = chat_cfg_gen_;
                m.lk_width = -1;
            }
            if (m.lk_width != width || m.lk_font != fs || m.lk_emote != emote_h || (m.lk_pending && m.lk_gen != gen)) {
                layout_message(m, width, emote_h);
                m.lk_width = width;
                m.lk_font = fs;
                m.lk_emote = emote_h;
                m.lk_gen = gen;
            }
            ImVec2 pos = ImGui::GetCursorScreenPos();
            pos.x = ImGui::GetWindowPos().x + 6 * s;
            ImVec2 size(width, std::max(1.0f, m.height));
            if (ImGui::IsRectVisible(pos, pos + size)) draw_message(m, pos, width, t, i);
            ImGui::Dummy(size);
        }

        if (ImGui::BeginPopup("##msgctx")) {
            if (context_msg_ >= 0 && context_msg_ < (int)msgs.size()) {
                ChatMessage& m = msgs[context_msg_];
                if (ImGui::MenuItem("Copy message"))
                    ImGui::SetClipboardText((m.text.empty() ? m.system_text : m.text).c_str());
                if (!m.login.empty()) {
                    if (ImGui::MenuItem("Copy username")) ImGui::SetClipboardText(m.login.c_str());
                    if (ImGui::MenuItem("Reply")) {
                        snprintf(input_, sizeof input_, "@%s ", m.display_name.c_str());
                        focus_input_ = true;
                        clear_selection_ = true;
                    }
                }
            }
            ImGui::EndPopup();
        }
        if (room->scroll_to_bottom || at_bottom) ImGui::SetScrollHereY(1.0f);
        room->scroll_to_bottom = false;
    }
    ImGui::PopFont();

    // "More messages below" pill when scrolled up
    if (room && !at_bottom && !room->messages.empty()) {
        ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
        const char* label = "More messages below";
        ImVec2 ts = ImGui::CalcTextSize(label);
        ImVec2 bsz(ts.x + 20 * s, ts.y + 10 * s);
        ImGui::SetCursorScreenPos(ImVec2(wp.x + (ws.x - bsz.x) * 0.5f, wp.y + ws.y - bsz.y - 8 * s));
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(145, 70, 255, 230));
        if (ImGui::Button(label, bsz)) room->scroll_to_bottom = true;
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();

    ImGui::Spacing();
    draw_chat_input(room);
}

// ---------------------------------------------------------------- input & suggestions

bool App::suggestions_visible() const {
    return !sugg_.empty() && !sugg_dismissed_ && !cur_word_.empty() &&
           (input_active_ || sugg_pending_ != Pending::None);
}

void App::update_suggestions(const std::string& word) {
    sugg_.clear();
    sugg_sel_ = 0;
    ChatRoom* r = active_room();
    if (!r || !cfg_.suggestions || (int)word.size() < std::max(1, cfg_.suggestion_min_chars)) return;
    const size_t kMax = (size_t)std::clamp(cfg_.suggestion_count, 1, 20);

    if (word[0] == '@') {
        std::string pre = word.substr(1);
        for (auto& u : r->chatters)
            if (istarts_with(u, pre)) {
                sugg_.push_back({"@" + u, "Chatter", nullptr});
                if (sugg_.size() >= kMax) break;
            }
        return;
    }

    // Rank: exact match, then prefix (shortest first), then contains.
    std::string lw = to_lower(word);
    struct Cand {
        int rank;
        const std::string* name;
        EmotePtr e;
    };
    std::vector<Cand> cands;
    auto consider = [&](const std::string& name, const EmotePtr& e) {
        std::string ln = to_lower(name);
        int rank;
        if (ln == lw)
            rank = 0;
        else if (ln.rfind(lw, 0) == 0)
            rank = 1;
        else if (lw.size() >= 3 && ln.find(lw) != std::string::npos)
            rank = 2;
        else
            return;
        cands.push_back({rank, &name, e});
    };
    for (const EmoteMap* map : emote_maps(*r))
        for (auto& [name, e] : *map) consider(name, e);
    for (auto& [id, e] : twitch_emotes_) consider(e->name, e);
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
        if (a.rank != b.rank) return a.rank < b.rank;
        if (a.name->size() != b.name->size()) return a.name->size() < b.name->size();
        return *a.name < *b.name;
    });
    for (auto& c : cands) {
        if (std::any_of(sugg_.begin(), sugg_.end(), [&](auto& s) { return s.text == *c.name; })) continue;
        touch(c.e);
        sugg_.push_back({*c.name, c.e->provider, c.e});
        if (sugg_.size() >= kMax) break;
    }
}

void App::draw_chat_input(ChatRoom* room) {
    bool can_send = room && (!cfg_.login.empty() || debug_input_);
    const char* hint = can_send ? "Send a message" : (cfg_.login.empty() ? "Sign in to chat" : "Pick a channel");

    // Esc closes the suggestion list without ImGui's default "revert the text" behavior.
    bool esc_dismiss = input_active_ && suggestions_visible() && ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    // Enter deactivates the text box, so remember whether the list was up before it does.
    bool sugg_before = suggestions_visible();
    std::string saved = esc_dismiss ? std::string(input_) : std::string();

    ImGui::BeginDisabled(!can_send);
    ImGui::SetNextItemWidth(-(rewards_button_width() + ImGui::GetStyle().ItemSpacing.x));
    if (focus_input_ && can_send) {
        ImGui::SetKeyboardFocusHere();
        focus_input_ = false;
    }
    bool enter = ImGui::InputTextWithHint(
        "##chatinput", hint, input_, sizeof input_,
        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCompletion |
            ImGuiInputTextFlags_CallbackHistory | ImGuiInputTextFlags_CallbackAlways,
        [](ImGuiInputTextCallbackData* d) { return static_cast<App*>(d->UserData)->input_callback(d); }, this);
    input_active_ = ImGui::IsItemActive();
    ImVec2 imin = ImGui::GetItemRectMin();
    float iw = ImGui::GetItemRectSize().x;
    ImGui::EndDisabled();
    ImGui::SameLine();
    draw_rewards_button(room);

    if (esc_dismiss) {
        snprintf(input_, sizeof input_, "%s", saved.c_str());
        sugg_dismissed_ = true;
        focus_input_ = true;
        clear_selection_ = true;
    }
    if (enter) {
        // First Enter completes a partly typed emote; Enter on a complete word sends.
        if (sugg_before && !sugg_.empty() && cur_word_ != sugg_[sugg_sel_].text)
            sugg_pending_ = Pending::Enter;
        else
            send_chat();
        focus_input_ = true;
    }
    if (suggestions_visible()) draw_suggestions(imin, iw);
}

void App::draw_suggestions(ImVec2 input_min, float width) {
    float s = cfg_.ui_scale;
    float img_h = 28 * s;
    float row_h = std::max(ImGui::GetTextLineHeight(), img_h) + 4 * s;
    int n = (int)sugg_.size();
    ImGuiStyle& st = ImGui::GetStyle();
    float pad = 4 * s;
    float hint_h = ImGui::GetTextLineHeight();
    float h = n * row_h + (n - 1) * st.ItemSpacing.y + hint_h + st.ItemSpacing.y + pad * 2;

    ImGui::SetNextWindowPos(ImVec2(input_min.x, input_min.y - 4 * s), ImGuiCond_Always, ImVec2(0, 1));
    ImGui::SetNextWindowSize(ImVec2(width, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::Begin("##suggest", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImDrawList* dl = ImGui::GetWindowDrawList();
    double t = now_seconds();
    for (int i = 0; i < n; i++) {
        auto& sg = sugg_[i];
        ImGui::PushID(i);
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Selectable("##row", i == sugg_sel_, 0, ImVec2(0, row_h));
        // React on press: the click moves focus off the chat box, which would hide this list before release.
        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            sugg_sel_ = i;
            sugg_pending_ = Pending::Enter;
            focus_input_ = true;
        }
        float x = p.x + 6 * s;
        if (sg.emote) {
            Image* img = sg.emote->img.get();
            float iw = img_h;
            if (img && img->ready()) {
                iw = std::min(img_h * img->width / std::max(1, img->height), img_h * 3);
                dl->AddImage(img->frame(t), ImVec2(x, p.y + (row_h - img_h) * 0.5f),
                             ImVec2(x + iw, p.y + (row_h + img_h) * 0.5f));
                if (img->animated()) any_anim_visible_ = true;
            }
            x += iw + 8 * s;
        }
        float ty = p.y + (row_h - ImGui::GetTextLineHeight()) * 0.5f;
        dl->AddText(ImVec2(x, ty), IM_COL32_WHITE, sg.text.c_str());
        ImVec2 ps = ImGui::CalcTextSize(sg.provider.c_str());
        dl->AddText(ImVec2(p.x + width - pad * 2 - ps.x - 6 * s, ty), IM_COL32(140, 140, 150, 255), sg.provider.c_str());
        ImGui::PopID();
    }
    ImGui::TextDisabled("Enter/Tab: complete   Up/Down: choose   Esc: close");
    ImGui::End();
    ImGui::PopStyleVar();
}

int App::input_callback(ImGuiInputTextCallbackData* d) {
    auto replace = [&](int start, int end, const std::string& text) {
        d->DeleteChars(start, end - start);
        d->InsertChars(start, text.c_str());
        d->CursorPos = start + (int)text.size();
        d->SelectionStart = d->SelectionEnd = d->CursorPos;
    };
    int n = (int)sugg_.size();

    switch (d->EventFlag) {
    case ImGuiInputTextFlags_CallbackAlways: {
        // A completion chosen with Enter or a click is applied here, once the box is active again.
        if (sugg_pending_ != Pending::None) {
            if (n > 0 && sugg_sel_ < n && sugg_end_ <= d->BufTextLen && sugg_start_ <= sugg_end_)
                replace(sugg_start_, sugg_end_, sugg_[sugg_sel_].text + " ");
            sugg_pending_ = Pending::None;
            clear_selection_ = false;
        }
        if (clear_selection_) {
            d->CursorPos = d->BufTextLen;
            d->SelectionStart = d->SelectionEnd = d->CursorPos;
            clear_selection_ = false;
        }
        int end = d->CursorPos, start = end;
        while (start > 0 && d->Buf[start - 1] != ' ') start--;
        cur_word_.assign(d->Buf + start, end - start);
        sugg_start_ = start;
        sugg_end_ = end;
        // Keep the list while Tab-cycling through it; rebuild when the user types.
        bool typed = cur_word_ != sugg_word_ && (sugg_applied_.empty() || cur_word_ != sugg_applied_);
        bool reloaded = sugg_gen_ != emote_gen_ && sugg_applied_.empty();  // emotes arrived after typing
        if (typed || reloaded) {
            sugg_gen_ = emote_gen_;
            if (typed) sugg_dismissed_ = false;  // Esc'd lists stay closed until the next keystroke
            sugg_word_ = cur_word_;
            sugg_applied_.clear();
            update_suggestions(cur_word_);
        }
        break;
    }
    case ImGuiInputTextFlags_CallbackCompletion:  // Tab
        if (n > 0 && !sugg_dismissed_) {
            if (!sugg_applied_.empty() && cur_word_ == sugg_applied_) sugg_sel_ = (sugg_sel_ + 1) % n;
            sugg_applied_ = sugg_[sugg_sel_].text;
            replace(sugg_start_, sugg_end_, sugg_applied_);
            cur_word_ = sugg_applied_;
            sugg_end_ = sugg_start_ + (int)sugg_applied_.size();
        }
        break;
    case ImGuiInputTextFlags_CallbackHistory:  // Up / Down
        if (n > 0 && !sugg_dismissed_) {
            if (d->EventKey == ImGuiKey_UpArrow) sugg_sel_ = (sugg_sel_ + n - 1) % n;
            if (d->EventKey == ImGuiKey_DownArrow) sugg_sel_ = (sugg_sel_ + 1) % n;
        }
        break;
    default:
        break;
    }
    return 0;
}
