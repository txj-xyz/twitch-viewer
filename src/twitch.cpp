#include "twitch.hpp"

#include <algorithm>
#include <random>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "http.hpp"
#include "util.hpp"

using json = nlohmann::json;

namespace twitch {

const char* kScopes = "chat:read chat:edit user:read:follows";

namespace {

// Public client id of the twitch.tv web player; used by every third-party player for GQL.
constexpr const char* kGqlClientId = "kimne78kx3ncx6brgo4mv6wki5h1ko";

HttpResponse gql(const json& body, int timeout = 15) {
    return http_do({"POST",
                    "https://gql.twitch.tv/gql",
                    {std::string("Client-ID: ") + kGqlClientId, "Content-Type: text/plain;charset=UTF-8"},
                    body.dump(),
                    timeout});
}

std::vector<std::string> helix_headers(const Auth& a) {
    return {"Client-Id: " + a.client_id, "Authorization: Bearer " + a.token};
}

std::string jstr(const json& j, const char* key) {
    auto it = j.find(key);
    return (it != j.end() && it->is_string()) ? it->get<std::string>() : std::string();
}

bool fetch_channels_gql(const std::vector<std::string>& logins, std::vector<ChannelInfo>& out, std::string& err) {
    static const char* q =
        "query($logins:[String!]){users(logins:$logins){id login displayName profileImageURL(width:70) "
        "broadcastSettings{title} stream{viewersCount game{displayName}}}}";
    for (size_t i = 0; i < logins.size(); i += 100) {
        std::vector<std::string> batch(logins.begin() + i, logins.begin() + std::min(logins.size(), i + 100));
        auto res = gql({{"query", q}, {"variables", {{"logins", batch}}}});
        if (!res.ok()) {
            err = "GQL: " + res.describe();
            return false;
        }
        json j = json::parse(res.body, nullptr, false);
        if (j.is_discarded() || !j.contains("data") || !j["data"].is_object() || !j["data"]["users"].is_array()) {
            err = "GQL: unexpected response: " + res.body.substr(0, 200);
            return false;
        }
        for (auto& u : j["data"]["users"]) {
            if (!u.is_object()) continue;
            ChannelInfo c;
            c.id = jstr(u, "id");
            c.login = jstr(u, "login");
            c.display_name = jstr(u, "displayName");
            c.avatar_url = jstr(u, "profileImageURL");
            if (u.contains("broadcastSettings") && u["broadcastSettings"].is_object())
                c.title = jstr(u["broadcastSettings"], "title");
            if (u.contains("stream") && u["stream"].is_object()) {
                auto& s = u["stream"];
                c.live = true;
                c.viewers = s.value("viewersCount", 0);
                if (s.contains("game") && s["game"].is_object()) c.game = jstr(s["game"], "displayName");
            }
            out.push_back(std::move(c));
        }
    }
    return true;
}

bool fetch_channels_helix(const std::vector<std::string>& logins, const Auth& auth, std::vector<ChannelInfo>& out,
                          std::string& err) {
    for (size_t i = 0; i < logins.size(); i += 100) {
        std::string uq, sq;
        for (size_t k = i; k < std::min(logins.size(), i + 100); k++) {
            uq += (uq.empty() ? "?login=" : "&login=") + url_encode(logins[k]);
            sq += (sq.empty() ? "?first=100&user_login=" : "&user_login=") + url_encode(logins[k]);
        }
        auto ures = http_get("https://api.twitch.tv/helix/users" + uq, helix_headers(auth));
        auto sres = http_get("https://api.twitch.tv/helix/streams" + sq, helix_headers(auth));
        if (!ures.ok() || !sres.ok()) {
            err = "Helix: " + (ures.ok() ? sres.describe() : ures.describe());
            return false;
        }
        json uj = json::parse(ures.body, nullptr, false), sj = json::parse(sres.body, nullptr, false);
        if (uj.is_discarded() || sj.is_discarded()) {
            err = "Helix: bad JSON";
            return false;
        }
        std::unordered_map<std::string, json> streams;
        for (auto& s : sj.value("data", json::array())) streams[jstr(s, "user_login")] = s;
        for (auto& u : uj.value("data", json::array())) {
            ChannelInfo c;
            c.id = jstr(u, "id");
            c.login = jstr(u, "login");
            c.display_name = jstr(u, "display_name");
            c.avatar_url = jstr(u, "profile_image_url");
            if (auto it = streams.find(c.login); it != streams.end()) {
                c.live = true;
                c.viewers = it->second.value("viewer_count", 0);
                c.title = jstr(it->second, "title");
                c.game = jstr(it->second, "game_name");
            }
            out.push_back(std::move(c));
        }
    }
    return true;
}

// Parse a Twitch master playlist into variants (best first).
std::vector<StreamVariant> parse_master_playlist(const std::string& m3u8) {
    std::unordered_map<std::string, std::string> names;  // GROUP-ID -> NAME
    std::vector<StreamVariant> out;
    auto attr = [](const std::string& line, const std::string& key) -> std::string {
        size_t p = line.find(key + "=");
        if (p == std::string::npos) return {};
        p += key.size() + 1;
        if (p < line.size() && line[p] == '"') {
            size_t e = line.find('"', p + 1);
            return line.substr(p + 1, e == std::string::npos ? std::string::npos : e - p - 1);
        }
        size_t e = line.find(',', p);
        return line.substr(p, e == std::string::npos ? std::string::npos : e - p);
    };
    StreamVariant pending;
    bool have_pending = false;
    for (auto& raw : split(m3u8, '\n')) {
        std::string line = trim(raw);
        if (line.empty()) continue;
        if (line.rfind("#EXT-X-MEDIA:", 0) == 0) {
            names[attr(line, "GROUP-ID")] = attr(line, "NAME");
        } else if (line.rfind("#EXT-X-STREAM-INF:", 0) == 0) {
            pending = {};
            pending.group = attr(line, "VIDEO");
            std::string bw = attr(line, "BANDWIDTH");
            pending.bandwidth = bw.empty() ? 0 : std::atol(bw.c_str());
            have_pending = true;
        } else if (line[0] != '#' && have_pending) {
            pending.url = line;
            auto it = names.find(pending.group);
            pending.name = it != names.end() && !it->second.empty() ? it->second : pending.group;
            out.push_back(pending);
            have_pending = false;
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const StreamVariant& a, const StreamVariant& b) {
        bool aa = a.group == "audio_only", ba = b.group == "audio_only";
        if (aa != ba) return ba;  // audio-only last
        return a.bandwidth > b.bandwidth;
    });
    return out;
}

}  // namespace

bool fetch_channels(const std::vector<std::string>& logins, const Auth& auth, std::vector<ChannelInfo>& out,
                    std::string& err) {
    if (logins.empty()) return true;
    std::vector<ChannelInfo> tmp;
    if (fetch_channels_gql(logins, tmp, err)) {
        out = std::move(tmp);
        return true;
    }
    if (auth.valid()) {
        tmp.clear();
        std::string err2;
        if (fetch_channels_helix(logins, auth, tmp, err2)) {
            out = std::move(tmp);
            return true;
        }
        err += "; " + err2;
    }
    return false;
}

bool fetch_stream_variants(const std::string& login, std::vector<StreamVariant>& out, std::string& err,
                           const std::string& player_type, const std::string& platform, int timeout) {
    static const char* q =
        "query PlaybackAccessToken_Template($login: String!, $isLive: Boolean!, $vodID: ID!, $isVod: Boolean!, "
        "$playerType: String!, $platform: String!) { streamPlaybackAccessToken(channelName: $login, params: "
        "{platform: $platform, playerBackend: \"mediaplayer\", playerType: $playerType}) @include(if: $isLive) "
        "{ value signature __typename } videoPlaybackAccessToken(id: $vodID, params: {platform: $platform, "
        "playerBackend: \"mediaplayer\", playerType: $playerType}) @include(if: $isVod) { value signature "
        "__typename }}";
    json body = {{"operationName", "PlaybackAccessToken_Template"},
                 {"query", q},
                 {"variables",
                  {{"isLive", true},
                   {"login", login},
                   {"isVod", false},
                   {"vodID", ""},
                   {"playerType", player_type},
                   {"platform", platform}}}};
    auto res = gql(body, timeout);
    if (!res.ok()) {
        err = "token request failed: " + res.describe();
        return false;
    }
    json j = json::parse(res.body, nullptr, false);
    const json* tok = nullptr;
    if (!j.is_discarded() && j.contains("data") && j["data"].is_object()) {
        auto& d = j["data"];
        if (d.contains("streamPlaybackAccessToken") && d["streamPlaybackAccessToken"].is_object())
            tok = &d["streamPlaybackAccessToken"];
    }
    if (!tok) {
        err = "no playback token (channel may not exist): " + res.body.substr(0, 200);
        return false;
    }
    std::string value = jstr(*tok, "value"), sig = jstr(*tok, "signature");

    static std::mt19937 rng{std::random_device{}()};
    std::string url = "https://usher.ttvnw.net/api/channel/hls/" + url_encode(login) +
                      ".m3u8?allow_source=true&allow_audio_only=true&fast_bread=true"
                      "&playlist_include_framerate=true&player_backend=mediaplayer"
                      "&p=" + std::to_string(rng() % 9999999) +
                      "&sig=" + url_encode(sig) + "&token=" + url_encode(value);
    auto pl = http_do({"GET", url, {}, {}, timeout});
    if (pl.status == 404) {
        err = "offline";
        return false;
    }
    if (!pl.ok()) {
        err = "playlist request failed: " + pl.describe();
        return false;
    }
    out = parse_master_playlist(pl.body);
    if (out.empty()) {
        err = "playlist had no streams";
        return false;
    }
    return true;
}

bool fetch_followed_live(const Auth& auth, const std::string& user_id, std::vector<ChannelInfo>& out,
                         std::string& err) {
    std::string cursor;
    out.clear();
    for (int page = 0; page < 5; page++) {
        std::string url = "https://api.twitch.tv/helix/streams/followed?first=100&user_id=" + url_encode(user_id);
        if (!cursor.empty()) url += "&after=" + url_encode(cursor);
        auto res = http_get(url, helix_headers(auth));
        if (!res.ok()) {
            err = res.status == 401 ? "invalid" : res.describe();
            return false;
        }
        json j = json::parse(res.body, nullptr, false);
        if (j.is_discarded()) {
            err = "bad JSON";
            return false;
        }
        for (auto& s : j.value("data", json::array())) {
            ChannelInfo c;
            c.id = jstr(s, "user_id");
            c.login = jstr(s, "user_login");
            c.display_name = jstr(s, "user_name");
            c.live = true;
            c.viewers = s.value("viewer_count", 0);
            c.title = jstr(s, "title");
            c.game = jstr(s, "game_name");
            out.push_back(std::move(c));
        }
        cursor.clear();
        if (j.contains("pagination") && j["pagination"].is_object()) cursor = jstr(j["pagination"], "cursor");
        if (cursor.empty()) break;
    }
    return true;
}

bool fetch_badges(const Auth& auth, const std::string& channel_id, std::vector<Badge>& out, std::string& err) {
    out.clear();
    if (auth.valid()) {
        std::string url = channel_id.empty() ? "https://api.twitch.tv/helix/chat/badges/global"
                                             : "https://api.twitch.tv/helix/chat/badges?broadcaster_id=" + url_encode(channel_id);
        auto res = http_get(url, helix_headers(auth));
        json j = res.ok() ? json::parse(res.body, nullptr, false) : json();
        if (j.is_object() && j.contains("data") && j["data"].is_array()) {
            for (auto& set : j["data"]) {
                std::string sid = jstr(set, "set_id");
                for (auto& v : set.value("versions", json::array()))
                    out.push_back({sid, jstr(v, "id"), jstr(v, "title"), jstr(v, "image_url_2x")});
            }
            return true;
        }
        err = res.ok() ? "unexpected badge response" : res.describe();
        // fall through to GQL
    }
    std::string fields = "setID version title imageURL(size: DOUBLE)";
    std::string q = channel_id.empty()
                        ? "query { badges { " + fields + " } }"
                        : "query { user(id: " + json(channel_id).dump() + ") { broadcastBadges { " + fields + " } } }";
    auto res = gql(json{{"query", q}});
    json j = res.ok() ? json::parse(res.body, nullptr, false) : json();
    const json* list = nullptr;
    if (j.is_object() && j.contains("data") && j["data"].is_object()) {
        const json& d = j["data"];
        if (channel_id.empty() && d.contains("badges"))
            list = &d["badges"];
        else if (d.contains("user") && d["user"].is_object() && d["user"].contains("broadcastBadges"))
            list = &d["user"]["broadcastBadges"];
    }
    if (!list || !list->is_array()) {
        if (err.empty()) err = res.ok() ? "unexpected badge response" : res.describe();
        return false;
    }
    for (auto& b : *list)
        if (b.is_object()) out.push_back({jstr(b, "setID"), jstr(b, "version"), jstr(b, "title"), jstr(b, "imageURL")});
    err.clear();
    return true;
}

bool start_device_flow(const std::string& client_id, DeviceCode& out, std::string& err) {
    auto res = http_do({"POST",
                        "https://id.twitch.tv/oauth2/device",
                        {"Content-Type: application/x-www-form-urlencoded"},
                        form_encode({{"client_id", client_id}, {"scopes", kScopes}}),
                        15});
    json j = json::parse(res.body, nullptr, false);
    if (!res.ok() || j.is_discarded()) {
        err = res.describe();
        if (!j.is_discarded() && j.contains("message")) err = jstr(j, "message");
        return false;
    }
    out.device_code = jstr(j, "device_code");
    out.user_code = jstr(j, "user_code");
    out.verification_uri = jstr(j, "verification_uri");
    out.interval = j.value("interval", 5);
    out.expires_in = j.value("expires_in", 1800);
    return !out.device_code.empty();
}

PollResult poll_device_flow(const std::string& client_id, const std::string& device_code, std::string& access,
                            std::string& refresh, std::string& err) {
    auto res = http_do({"POST",
                        "https://id.twitch.tv/oauth2/token",
                        {"Content-Type: application/x-www-form-urlencoded"},
                        form_encode({{"client_id", client_id},
                                     {"scopes", kScopes},
                                     {"device_code", device_code},
                                     {"grant_type", "urn:ietf:params:oauth:grant-type:device_code"}}),
                        15});
    json j = json::parse(res.body, nullptr, false);
    if (res.ok() && !j.is_discarded() && j.contains("access_token")) {
        access = jstr(j, "access_token");
        refresh = jstr(j, "refresh_token");
        return PollResult::Success;
    }
    std::string msg = j.is_discarded() ? res.describe() : jstr(j, "message");
    if (msg == "authorization_pending") return PollResult::Pending;
    if (msg == "slow_down") return PollResult::SlowDown;
    if (!res.error.empty()) return PollResult::Pending;  // transient network issue; keep polling
    err = msg.empty() ? res.describe() : msg;
    return PollResult::Failed;
}

bool refresh_token(const std::string& client_id, const std::string& refresh, std::string& access_out,
                   std::string& refresh_out, std::string& err) {
    auto res = http_do({"POST",
                        "https://id.twitch.tv/oauth2/token",
                        {"Content-Type: application/x-www-form-urlencoded"},
                        form_encode({{"client_id", client_id},
                                     {"grant_type", "refresh_token"},
                                     {"refresh_token", refresh}}),
                        15});
    json j = json::parse(res.body, nullptr, false);
    if (!res.ok() || j.is_discarded() || !j.contains("access_token")) {
        err = res.describe();
        return false;
    }
    access_out = jstr(j, "access_token");
    refresh_out = jstr(j, "refresh_token");
    return true;
}

bool validate_token(const std::string& token, TokenInfo& out, std::string& err) {
    auto res = http_get("https://id.twitch.tv/oauth2/validate", {"Authorization: OAuth " + token});
    if (res.status == 401) {
        err = "invalid";
        return false;
    }
    json j = json::parse(res.body, nullptr, false);
    if (!res.ok() || j.is_discarded()) {
        err = res.describe();
        return false;
    }
    out.client_id = jstr(j, "client_id");
    out.login = jstr(j, "login");
    out.user_id = jstr(j, "user_id");
    out.expires_in = j.value("expires_in", 0);
    return true;
}

}  // namespace twitch
