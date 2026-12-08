#pragma once
#include <string>
#include <vector>

// All functions here are blocking: call them from worker threads.
namespace twitch {

struct Auth {
    std::string client_id;
    std::string token;
    bool valid() const { return !client_id.empty() && !token.empty(); }
};

struct ChannelInfo {
    std::string id, login, display_name, avatar_url;
    bool live = false;
    int viewers = 0;
    std::string title, game;
};

struct StreamVariant {
    std::string group;  // "chunked", "720p60", "audio_only", ...
    std::string name;   // "1080p60 (source)"
    std::string url;
    long bandwidth = 0;
};

// Live status / metadata for up to any number of logins (batched internally).
bool fetch_channels(const std::vector<std::string>& logins, const Auth& auth, std::vector<ChannelInfo>& out,
                    std::string& err);

// Resolves the HLS variants for a live channel. err == "offline" when the channel isn't live.
// player_type/platform select which player Twitch thinks is asking ("site", "embed", "autoplay", ...).
bool fetch_stream_variants(const std::string& login, std::vector<StreamVariant>& out, std::string& err,
                           const std::string& player_type = "site", const std::string& platform = "web",
                           int timeout = 15);

// Live streams the signed-in user follows (Helix, needs user:read:follows).
bool fetch_followed_live(const Auth& auth, const std::string& user_id, std::vector<ChannelInfo>& out,
                         std::string& err);

// Chat badge images. Global badges when channel_id is empty, otherwise that channel's own
// subscriber/bits badges. Uses Helix when signed in, the web GraphQL API otherwise.
struct Badge {
    std::string set_id, version, title, url;
};
bool fetch_badges(const Auth& auth, const std::string& channel_id, std::vector<Badge>& out, std::string& err);

// --- OAuth (device code grant, public client) ---
extern const char* kScopes;

struct DeviceCode {
    std::string device_code, user_code, verification_uri;
    int interval = 5;
    int expires_in = 1800;
};
bool start_device_flow(const std::string& client_id, DeviceCode& out, std::string& err);

enum class PollResult { Pending, SlowDown, Success, Failed };
PollResult poll_device_flow(const std::string& client_id, const std::string& device_code, std::string& access,
                            std::string& refresh, std::string& err);

bool refresh_token(const std::string& client_id, const std::string& refresh, std::string& access_out,
                   std::string& refresh_out, std::string& err);

struct TokenInfo {
    std::string client_id, login, user_id;
    int expires_in = 0;
};
// Returns false with err == "invalid" if the token was rejected (401).
bool validate_token(const std::string& token, TokenInfo& out, std::string& err);

}  // namespace twitch
