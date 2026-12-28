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
// device_id, if set, is sent as X-Device-Id: Twitch keys viewer sessions (and their ads) on it.
bool fetch_stream_variants(const std::string& login, std::vector<StreamVariant>& out, std::string& err,
                           const std::string& player_type = "site", const std::string& platform = "web",
                           int timeout = 15, const std::string& device_id = {});

// A random 32-character hex id, like the ones Twitch's web player makes for X-Device-Id.
std::string random_device_id();

// Live streams the signed-in user follows (Helix, needs user:read:follows).
bool fetch_followed_live(const Auth& auth, const std::string& user_id, std::vector<ChannelInfo>& out,
                         std::string& err);

// Chat badge images. Global badges when channel_id is empty, otherwise that channel's own
// subscriber/bits badges. Uses Helix when signed in, the web GraphQL API otherwise.
struct Badge {
    std::string set_id, version, title, url;
};
bool fetch_badges(const Auth& auth, const std::string& channel_id, std::vector<Badge>& out, std::string& err);

// A poll or a Channel Points prediction.
struct Vote {
    enum Kind { Poll, Prediction };
    // In the order they happen. Hidden: removed by Twitch or a moderator.
    enum State { Active, Locked, Ended, Canceled, Hidden };
    struct Option {
        std::string id, title, color;  // color: "BLUE" / "PINK" (predictions)
        long long amount = 0;          // votes, or points bet
        long long users = 0;
        bool winner = false;
    };
    Kind kind = Poll;
    State state = Active;
    std::string id, title;
    std::vector<Option> options;
    double ends_at = 0;  // now_seconds() time at which voting closes
    long long points_per_vote = 0, bits_per_vote = 0;  // price of extra votes in a poll (0: not offered)
    long long total() const {
        long long n = 0;
        for (auto& o : options) n += o.amount;
        return n;
    }
};
Vote::State vote_state(const std::string& status);
double parse_time(const std::string& iso);  // "2026-01-31T12:00:00.123Z" -> Unix seconds (0 if malformed)

struct Reward {
    std::string id, title, prompt, image_url;
    long long cost = 0;
    bool available = true, sub_only = false;
};
struct Cheermote {
    std::string prefix;  // lowercase
    struct Tier {
        long long bits;
        std::string url;
    };
    std::vector<Tier> tiers;  // ascending
};
// What a channel offers for Channel Points and Bits, plus its open predictions.
// All public data, read anonymously. Twitch only shows running polls through EventClient.
struct Interactions {
    bool points_enabled = false;
    std::string points_name, points_icon;  // empty: the default "Channel Points"
    std::vector<Reward> rewards;           // cheapest first
    std::vector<Vote> predictions;
    std::vector<Cheermote> cheermotes;     // global and the channel's own
};
bool fetch_interactions(const std::string& channel_id, Interactions& out, std::string& err);

// Public client id of the twitch.tv web player.
extern const char* const kWebClientId;

// --- OAuth (the sign-in itself is in oauth.hpp) ---
extern const char* kScopes;

// Only tokens from the old device-code sign-in have a refresh token; browser sign-ins don't.
bool refresh_token(const std::string& client_id, const std::string& refresh, std::string& access_out,
                   std::string& refresh_out, std::string& err);

struct TokenInfo {
    std::string client_id, login, user_id;
    int expires_in = 0;
};
// Returns false with err == "invalid" if the token was rejected (401).
bool validate_token(const std::string& token, TokenInfo& out, std::string& err);

}  // namespace twitch
