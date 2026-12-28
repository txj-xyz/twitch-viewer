#include "config.hpp"

#include <cstdio>
#include <fstream>
#include <filesystem>
#include <sstream>

#include <nlohmann/json.hpp>

#include "util.hpp"

using json = nlohmann::json;

std::string Config::path() { return config_dir() + "/config.json"; }

template <typename T>
static void get_to(const json& j, const char* key, T& out) {
    if (auto it = j.find(key); it != j.end() && !it->is_null()) {
        try {
            out = it->get<T>();
        } catch (...) {
        }
    }
}

void Config::load() {
    std::ifstream f(fs_path(path()));
    if (!f) return;
    std::stringstream ss;
    ss << f.rdbuf();
    json j = json::parse(ss.str(), nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        fprintf(stderr, "config: could not parse %s, using defaults\n", path().c_str());
        return;
    }
    get_to(j, "client_id", client_id);
    get_to(j, "oauth_client_id", oauth_client_id);
    get_to(j, "access_token", access_token);
    get_to(j, "refresh_token", refresh_token);
    get_to(j, "login", login);
    get_to(j, "user_id", user_id);
    get_to(j, "favorites", favorites);
    get_to(j, "volume", volume);
    get_to(j, "muted", muted);
    get_to(j, "quality", quality);
    get_to(j, "hwdec", hwdec);
    get_to(j, "block_ads", block_ads);
    get_to(j, "ui_scale", ui_scale);
    get_to(j, "chat_font_size", chat_font_size);
    get_to(j, "emote_height", emote_height);
    get_to(j, "show_timestamps", show_timestamps);
    get_to(j, "live_first", live_first);
    get_to(j, "show_sidebar", show_sidebar);
    get_to(j, "show_chat", show_chat);
    get_to(j, "window_w", window_w);
    get_to(j, "window_h", window_h);
    get_to(j, "layout", layout);
    get_to(j, "restore_session", restore_session);
    get_to(j, "audio_follows_focus", audio_follows_focus);
    get_to(j, "session", session);
    get_to(j, "free_rects", free_rects);
    get_to(j, "chat_tab_focuses_stream", chat_tab_focuses_stream);
    get_to(j, "session_audio", session_audio);
    get_to(j, "grid_cols", grid_cols);
    get_to(j, "grid_rows", grid_rows);
    get_to(j, "side_split", side_split);
    get_to(j, "bottom_split", bottom_split);
    get_to(j, "side_tiles", side_tiles);
    get_to(j, "bottom_tiles", bottom_tiles);
    get_to(j, "refresh_interval", refresh_interval);
    get_to(j, "buffer_mb", buffer_mb);
    get_to(j, "mpv_options", mpv_options);
    get_to(j, "controls_hide_sec", controls_hide_sec);
    get_to(j, "show_ad_badge", show_ad_badge);
    get_to(j, "timestamp_format", timestamp_format);
    get_to(j, "chat_history", chat_history);
    get_to(j, "chat_spacing", chat_spacing);
    get_to(j, "show_deleted", show_deleted);
    get_to(j, "highlight_mentions", highlight_mentions);
    get_to(j, "highlight_words", highlight_words);
    get_to(j, "ignored_users", ignored_users);
    get_to(j, "show_first_msg", show_first_msg);
    get_to(j, "show_votes", show_votes);
    get_to(j, "show_replies", show_replies);
    get_to(j, "animate_emotes", animate_emotes);
    get_to(j, "emoji_images", emoji_images);
    get_to(j, "emotes_7tv", emotes_7tv);
    get_to(j, "emotes_bttv", emotes_bttv);
    get_to(j, "emotes_ffz", emotes_ffz);
    get_to(j, "twitch_badges", twitch_badges);
    get_to(j, "stv_badges", stv_badges);
    get_to(j, "suggestions", suggestions);
    get_to(j, "suggestion_count", suggestion_count);
    get_to(j, "suggestion_min_chars", suggestion_min_chars);
}

void Config::reset_preferences() {
    Config d;
    d.client_id = client_id;
    d.oauth_client_id = oauth_client_id;
    d.access_token = access_token;
    d.refresh_token = refresh_token;
    d.login = login;
    d.user_id = user_id;
    d.favorites = favorites;
    d.session = session;
    d.free_rects = free_rects;
    d.session_audio = session_audio;
    d.window_w = window_w;
    d.window_h = window_h;
    *this = d;
}

void Config::save() const {
    json j = {
        {"client_id", client_id},
        {"access_token", access_token},
        {"refresh_token", refresh_token},
        {"login", login},
        {"user_id", user_id},
        {"favorites", favorites},
        {"volume", volume},
        {"muted", muted},
        {"quality", quality},
        {"hwdec", hwdec},
        {"block_ads", block_ads},
        {"ui_scale", ui_scale},
        {"chat_font_size", chat_font_size},
        {"emote_height", emote_height},
        {"show_timestamps", show_timestamps},
        {"live_first", live_first},
        {"show_sidebar", show_sidebar},
        {"show_chat", show_chat},
        {"window_w", window_w},
        {"window_h", window_h},
        {"layout", layout},
        {"restore_session", restore_session},
        {"audio_follows_focus", audio_follows_focus},
        {"session", session},
        {"free_rects", free_rects},
        {"chat_tab_focuses_stream", chat_tab_focuses_stream},
        {"session_audio", session_audio},
        {"grid_cols", grid_cols},
        {"grid_rows", grid_rows},
        {"side_split", side_split},
        {"bottom_split", bottom_split},
        {"side_tiles", side_tiles},
        {"bottom_tiles", bottom_tiles},
        {"refresh_interval", refresh_interval},
        {"buffer_mb", buffer_mb},
        {"mpv_options", mpv_options},
        {"controls_hide_sec", controls_hide_sec},
        {"show_ad_badge", show_ad_badge},
        {"timestamp_format", timestamp_format},
        {"chat_history", chat_history},
        {"chat_spacing", chat_spacing},
        {"show_deleted", show_deleted},
        {"highlight_mentions", highlight_mentions},
        {"highlight_words", highlight_words},
        {"ignored_users", ignored_users},
        {"show_first_msg", show_first_msg},
        {"show_votes", show_votes},
        {"show_replies", show_replies},
        {"animate_emotes", animate_emotes},
        {"emoji_images", emoji_images},
        {"emotes_7tv", emotes_7tv},
        {"emotes_bttv", emotes_bttv},
        {"emotes_ffz", emotes_ffz},
        {"twitch_badges", twitch_badges},
        {"stv_badges", stv_badges},
        {"suggestions", suggestions},
        {"suggestion_count", suggestion_count},
        {"suggestion_min_chars", suggestion_min_chars},
    };
    if (!oauth_client_id.empty()) j["oauth_client_id"] = oauth_client_id;  // only ever set by hand
    // Write atomically and keep it private: it holds the OAuth token.
    std::string p = path();
    std::string tmp = p + ".tmp";
    namespace fs = std::filesystem;
    {
        std::ofstream f(fs_path(tmp), std::ios::trunc);
        if (!f) return;
        f << j.dump(2);
    }
    std::error_code ec;
    fs::permissions(fs_path(tmp), fs::perms::owner_read | fs::perms::owner_write, ec);
    fs::rename(fs_path(tmp), fs_path(p), ec);  // replaces the old file, also on Windows
}
