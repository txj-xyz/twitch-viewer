#pragma once
#include <string>
#include <vector>

struct Config {
    // Auth
    std::string client_id;        // Client ID the stored token was issued to (refresh, revoke, Helix)
    std::string oauth_client_id;  // optional: sign in with this Client ID instead of the built-in one
    std::string access_token;
    std::string refresh_token;
    std::string login;
    std::string user_id;

    std::vector<std::string> favorites;

    // Player
    int volume = 80;
    bool muted = false;
    std::string quality = "chunked";  // HLS group id; "chunked" == source
    std::string hwdec = "auto-safe";
    bool block_ads = true;

    // UI
    float ui_scale = 1.0f;
    float chat_font_size = 15.0f;
    float emote_height = 28.0f;
    bool show_timestamps = false;
    bool live_first = true;
    bool show_sidebar = true;
    bool show_chat = true;
    int window_w = 1600, window_h = 900;

    // Multi-stream
    int layout = 0;                       // see App::Layout
    bool restore_session = true;          // reopen the streams that were open at exit
    bool audio_follows_focus = true;      // only the focused stream plays sound
    bool chat_tab_focuses_stream = false; // clicking a chat tab also focuses that tab's stream
    std::vector<std::string> session;     // channels open at exit, in tile order
    std::vector<std::vector<float>> free_rects;  // per session entry: x, y, w, h (0..1 of the video area)
    std::vector<std::vector<int>> session_audio;  // per session entry: volume, muted
    // Tile sizes in the tiled layouts (dragged with the dividers). Weights are fractions that sum to 1
    // and are reset to equal when the number of columns/rows/tiles changes.
    std::vector<float> grid_cols, grid_rows;
    float side_split = 0.75f, bottom_split = 0.75f;  // main tile's share of the width / height
    std::vector<float> side_tiles, bottom_tiles;

    // More settings (Settings window)
    int refresh_interval = 60;  // seconds between live-status refreshes
    int buffer_mb = 48;  // mpv demuxer cache per stream
    std::string mpv_options = "";  // extra mpv options, one key=value per line
    float controls_hide_sec = 2.5f;  // video controls fade after this many idle seconds
    bool show_ad_badge = true;  // show the "Ad blocked" label on the video
    int timestamp_format = 0;  // 0: 24h, 1: 24h with seconds, 2: 12h
    int chat_history = 1000;  // messages kept per channel
    float chat_spacing = 5.0f;  // gap between chat messages (px)
    bool show_deleted = true;  // keep deleted/timed-out messages, greyed out
    bool highlight_mentions = true;
    std::string highlight_words = "";  // comma-separated extra words to highlight
    std::string ignored_users = "";  // comma-separated logins whose messages are hidden
    bool show_first_msg = true;  // "First-time chat" marker
    bool show_votes = true;  // polls and predictions above the chat
    bool show_replies = true;  // "Replying to" line above replies
    bool animate_emotes = true;
    bool emoji_images = true;  // draw emoji as Twemoji images
    bool emotes_7tv = true;
    bool emotes_bttv = true;
    bool emotes_ffz = true;
    bool twitch_badges = true;
    bool stv_badges = true;
    bool suggestions = true;  // emote picker above the chat box
    int suggestion_count = 8;
    int suggestion_min_chars = 2;

    // Back to defaults, keeping the account, favorites and open streams.
    void reset_preferences();

    void load();
    void save() const;
    static std::string path();
};
