#pragma once
#include <cctype>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "imgui.h"

#include "config.hpp"
#include "events.hpp"
#include "hls_proxy.hpp"
#include "images.hpp"
#include "irc.hpp"
#include "oauth.hpp"
#include "player.hpp"
#include "tasks.hpp"
#include "twitch.hpp"

struct GLFWwindow;

// ---------------------------------------------------------------- chat model

struct Emote {
    std::string name, provider, url;
    int hint_w = 0, hint_h = 0;  // natural size if known before download (for stable layout)
    bool zero_width = false;
    std::shared_ptr<Image> img;  // set lazily the first time the emote is used
};
using EmotePtr = std::shared_ptr<Emote>;
using EmoteMap = std::unordered_map<std::string, EmotePtr>;

struct Seg {
    enum Kind : uint8_t { Text, EmoteK, Link };
    Kind kind = Text;
    bool space_before = true;
    std::string text;
    EmotePtr emote;
    std::vector<EmotePtr> overlays;  // 7TV zero-width emotes stacked on this one
    ImU32 col = 0;                   // text color, 0: the message's
};

struct LayoutItem {
    enum Kind : uint8_t { Text, Name, Image, Link, Badge };
    Kind kind = Text;
    ImVec2 pos, size;
    ImU32 col = 0;
    const char* b = nullptr;
    const char* e = nullptr;
    int seg = -1;
};

struct ChatMessage {
    std::string id, login, display_name, name_text, text, emotes_tag;
    std::string system_text;  // USERNOTICE / NOTICE / moderation line
    std::string reply_text;
    std::string timestamp;
    std::string user_id;
    std::string badges_tag, sub_months;   // raw IRC badges tag; months from badge-info
    std::vector<EmotePtr> tw_badges;      // resolved Twitch badges, in tag order
    std::vector<std::string> tw_badge_sets;
    time_t ts = 0;
    ImU32 color = 0;
    bool action = false, deleted = false, highlight = false;
    bool first_msg = false;  // the user's first message in this channel ("First-time chat")
    long long bits = 0;      // cheered with this message
    std::string reward_id, reward_text;  // Channel Points redemption: Twitch's id and the line shown for it
    EmotePtr badge;          // 7TV badge, filled in once the lookup returns
    std::vector<Seg> segs;

    // layout cache
    std::vector<LayoutItem> items;
    float lk_width = -1, lk_font = 0, lk_emote = 0;
    int lk_gen = -1, lk_cfg = -1;
    bool lk_pending = false;  // contained images that weren't loaded yet
    float height = 0;
};

// A channel's chat history and emotes. One per channel shown in any view.
// Local test views (TV_DEBUG_*) use "debug:N": the colon can't appear in a Twitch login.
inline bool is_debug_channel(const std::string& c) { return c.rfind("debug:", 0) == 0; }
// Name shown in the UI: test views named via TV_DEBUG_NAMES ("debug:name") show just the name.
inline std::string shown_name(const std::string& c) {
    if (!is_debug_channel(c)) return c;
    std::string rest = c.substr(6);
    return !rest.empty() && !std::isdigit((unsigned char)rest[0]) ? rest : c;
}

// A poll or prediction shown above the chat.
struct VoteCard {
    twitch::Vote vote;
    double updated = 0;  // when it last changed
    double ended = 0;    // when we saw it finish
    bool collapsed = false, dismissed = false;
};

struct ChatRoom {
    std::string channel, channel_id;
    std::deque<ChatMessage> messages;
    EmoteMap stv, bttv, ffz;  // channel emotes per provider
    std::unordered_map<std::string, EmotePtr> tw_badges;  // "set/version" -> channel badge (subs, bits)
    std::string emotes_for;   // Twitch id the channel emotes were loaded for
    std::deque<std::string> chatters;  // recent display names, newest first
    bool scroll_to_bottom = false;
    std::vector<VoteCard> votes;
    twitch::Interactions interact;  // rewards, cheermotes
    bool interact_loaded = false, interact_failed = false, interact_inflight = false;
    double interact_at = -1e9;      // when it was last loaded (or tried)
};

// One video tile.
struct StreamView {
    int id = 0;
    std::string channel;
    std::unique_ptr<Player> player;
    std::string player_error;
    std::vector<twitch::StreamVariant> variants;
    int variant_idx = -1;
    int seq = 0;  // bumps on every (re)load so late results are ignored
    bool resolving = false, offline = false;
    std::string status;
    int retries = 0;
    double retry_at = 0;
    int volume = 80;
    bool muted = false;
    ImVec4 free_rect{0.05f, 0.05f, 0.5f, 0.5f};  // Free layout: x, y, w, h as fractions of the video area
    double last_mouse_move = 0;
    bool controls_active = false;
};

// ---------------------------------------------------------------- app

class App {
public:
    enum Layout { Grid = 0, MainSide, MainBottom, Single, Free, LayoutCount };

    App(GLFWwindow* win, Config& cfg);
    ~App();

    void update();        // before ImGui::NewFrame
    void draw();          // ImGui frame
    void render_video();  // after ImGui::Render, before drawing
    void after_swap();
    double wait_timeout() const;
    void shutdown();

    int input_callback(struct ImGuiInputTextCallbackData* d);

    void open_channel(const std::string& login) { watch(login); }
    void open_channel_new(const std::string& login) { watch_new(login); }
    void debug_events(const std::string& path);  // replay poll/prediction messages, one JSON per line
    void debug_irc(const std::string& path);  // replay raw IRC lines into the focused stream's chat
    void restore_session();
    // Developer aids (env TV_DEBUG_*): play a local file, inject sample chat.
    void debug_play(const std::string& path);
    void debug_play_hls(const std::string& url);  // through the ad-filter proxy
    std::string next_debug_channel();
    void debug_chat() { debug_chat_pending_ = true; }
    void debug_focus(int index) {  // focus the index-th view (0 = first)
        if (index >= 0 && index < (int)views_.size()) set_active(views_[index]->id);
    }
    void debug_windows() { show_login_ = show_settings_ = debug_controls_ = true; }
    void debug_sign_in() { show_login_ = true; start_sign_in(); }
    void debug_settings(int tab) {
        show_settings_ = true;
        settings_tab_req_ = tab;
    }
    void debug_type(const std::string& text) {
        debug_input_ = true;
        snprintf(input_, sizeof input_, "%s", text.c_str());
        focus_input_ = true;
        clear_selection_ = true;
    }

private:
    // auth
    void check_auth(bool startup);
    // expected_client_id: reject a token that was issued to some other app (empty: accept any).
    void apply_token(const std::string& access, const std::string& refresh, const std::string& expected_client_id);
    void sign_out();
    std::string sign_in_client_id() const;  // config override, else the one built in
    void start_sign_in();
    void cancel_sign_in();
    twitch::Auth auth() const { return {token_client_id_, cfg_.access_token}; }

    // channels & views
    void refresh_channels();
    void watch(const std::string& login);      // in the focused view (or a first one)
    void watch_new(const std::string& login);  // in an additional view
    StreamView* add_view(const std::string& login, bool resolve = true);
    void set_view_channel(StreamView& v, const std::string& login, bool resolve = true);
    void close_view(int id);
    void set_active(int id);
    StreamView* find_view(int id);
    StreamView* view_for_channel(const std::string& login);
    StreamView* active_view() { return find_view(active_id_); }
    void apply_audio(StreamView& v);
    void resolve_stream(StreamView& v);
    void play_variant(StreamView& v, int idx);
    void sync_rooms();
    ChatRoom& ensure_room(const std::string& channel);
    ChatRoom* room_for(const std::string& channel);
    ChatRoom* active_room();
    bool is_favorite(const std::string& login) const;
    void add_favorite(const std::string& login);
    void remove_favorite(const std::string& login);
    void toggle_fullscreen();
    void apply_style();
    void save_session();

    // UI
    void draw_sidebar();
    bool draw_channel_row(const std::string& login, bool fav, int fav_index, int fav_count, int& action);
    void draw_video_area();
    void draw_toolbar();
    void draw_view(StreamView& v, ImVec2 pos, ImVec2 size, bool free_mode);
    std::vector<ImVec4> compute_layout(ImVec2 pos, ImVec2 size);
    void draw_splitters();
    void draw_mixer();
    void reset_tile_sizes();
    // A draggable divider between tiles (filled in by compute_layout).
    struct Splitter {
        ImVec2 min, max;        // handle rectangle
        bool vertical;          // a vertical line: drag left/right
        std::vector<float>* w;  // moves the border between w[i] and w[i + 1]...
        int i;
        float* frac;            // ...or this main-tile share (when w is null)
        float len;              // pixels that the weights / share refer to
    };
    std::vector<Splitter> splitters_;
    bool splitter_active_ = false;  // a divider is being dragged
    float split_start_a_ = 0, split_start_b_ = 0;  // its values when the drag started
    void draw_chat();
    void draw_chat_input(ChatRoom* room);
    void draw_suggestions(ImVec2 input_min, float width);
    void draw_login_window();
    void draw_settings_window();

    // chat (chat_view.cpp)
    void on_irc(const IrcMessage& m);
    void add_message(ChatRoom& r, ChatMessage&& m);
    void add_system(ChatRoom& r, const std::string& text);
    void build_segments(ChatRoom& r, ChatMessage& m);
    void add_words(ChatRoom& r, ChatMessage& m, std::string_view text, bool& first);
    EmotePtr lookup_emote(const ChatRoom& r, const std::string& word) const;
    EmotePtr emoji_emote(const std::string& text, const std::string& code);
    EmotePtr twitch_emote(const std::string& id, const std::string& name);
    void touch(const EmotePtr& e);
    void layout_message(ChatMessage& m, float width, float emote_h);
    void draw_message(ChatMessage& m, ImVec2 origin, float width, double t, int index);
    void draw_emote(const Emote& e, ImVec2 a, ImVec2 b, double t);
    void emote_tooltip(const Emote& e, double t);
    void load_global_emotes();
    void load_channel_emotes(ChatRoom& r, const std::string& twitch_id);
    void want_badge(ChatMessage& m);
    void resolve_badges(const ChatRoom& r, ChatMessage& m);
    void load_twitch_badges_global();
    std::vector<const EmoteMap*> emote_maps(const ChatRoom& r) const;  // enabled providers, by priority
    bool is_ignored(const std::string& login) const;
    void settings_changed(const Config& before);
    void draw_settings_general();
    void draw_settings_video();
    void draw_settings_chat();
    void draw_settings_emotes();
    void draw_settings_streams();
    void draw_settings_account();
    void draw_settings_shortcuts();
    void pump_badge_lookups();
    void rebuild_all_segments(ChatRoom& r);
    void send_chat();

    // polls, predictions, Channel Points, Bits (interact_view.cpp)
    void open_twitch_chat(const std::string& channel);  // the chat popout, in the browser
    void apply_vote(ChatRoom& r, const twitch::Vote& v);
    void load_interactions(ChatRoom& r);
    void update_interactions();
    void resolve_reward(const ChatRoom& r, ChatMessage& m);
    bool add_cheer(const ChatRoom& r, ChatMessage& m, const std::string& word);
    void draw_votes(ChatRoom& r);
    void draw_vote_card(ChatRoom& r, VoteCard& c, bool& dismiss);
    // Text with emoji as images. wrap: line width to wrap at (0: a single line). Returns the height used.
    float draw_emoji_text(ImVec2 pos, ImU32 col, const std::string& text, float wrap);
    float rewards_button_width() const;
    void draw_rewards_button(ChatRoom* r);
    void insert_into_input(const std::string& text);
    void update_suggestions(const std::string& word);
    ImU32 user_color(const std::string& login, const std::string& tag) const;

    GLFWwindow* win_;
    Config& cfg_;
    ImGuiStyle base_style_;
    float applied_scale_ = -1;

    MainQueue mq_;
    ThreadPool pool_{4};
    ImageCache images_{pool_, mq_};
    ChatClient chat_{mq_};
    EventClient events_{mq_};
    std::vector<std::string> event_ids_;  // channel ids events_ was last given
    HlsProxy proxy_;
    bool proxy_ok_ = false;

    // auth state
    std::string token_client_id_;
    bool auth_checking_ = false;
    bool reauth_tried_ = false;
    std::string auth_error_;
    bool show_login_ = false;
    std::string login_error_;
    oauth::Listener oauth_;
    bool signing_in_ = false;  // waiting for the browser to come back
    int sign_in_gen_ = 0;      // drops results from a sign-in that was cancelled
    std::string sign_in_url_;
    bool show_settings_ = false;

    // channels
    std::unordered_map<std::string, twitch::ChannelInfo> info_;
    std::vector<twitch::ChannelInfo> followed_live_;
    double next_refresh_ = 0;
    bool refresh_inflight_ = false;
    std::string refresh_error_;
    char add_buf_[128] = {};
    char add_view_buf_[128] = {};

    // views
    std::vector<std::unique_ptr<StreamView>> views_;  // tile order
    int active_id_ = -1;
    int next_view_id_ = 1;
    int pending_close_ = -1;
    int pending_swap_a_ = -1, pending_swap_b_ = -1;
    bool fullscreen_ = false;
    int saved_x_ = 0, saved_y_ = 0, saved_w_ = 0, saved_h_ = 0;
    static constexpr int kMaxViews = 9;
    int hover_view_id_ = -1;       // topmost view under the mouse this frame
    ImVec2 area_pos_, area_size_;  // video area (for Free layout drags)

    // chat
    std::unordered_map<std::string, std::unique_ptr<ChatRoom>> rooms_;
    std::string chat_status_;
    EmoteMap stv_global_, bttv_global_, ffz_global_;
    std::unordered_map<std::string, EmotePtr> tw_badges_global_;  // "set/version" -> badge
    bool tw_global_inflight_ = false, tw_global_loaded_ = false;
    double tw_global_retry_ = 0;
    int chat_cfg_gen_ = 0;          // bumped when a chat display setting changes (forces re-layout)
    std::string mpv_option_errors_;
    int settings_tab_req_ = -1;  // select this settings tab on the next frame
    std::unordered_map<std::string, std::string> self_badges_;  // channel -> our badges there (USERSTATE)
    char mpv_options_buf_[2048] = {};
    char highlight_buf_[512] = {}, ignore_buf_[512] = {};
    // 7TV badges: looked up per chatter in batches, cached for the session.
    std::unordered_map<std::string, EmotePtr> user_badge_;  // twitch user id -> badge (nullptr: none)
    std::unordered_map<std::string, EmotePtr> badges_;      // 7TV badge id -> badge
    std::vector<std::string> badge_queue_;
    bool badge_inflight_ = false;
    double badge_next_ = 0;
    std::unordered_map<std::string, EmotePtr> twitch_emotes_, emoji_, cheer_emotes_;
    std::string self_display_, self_color_tag_;
    char input_[512] = {};
    bool focus_input_ = false;
    bool clear_selection_ = false;  // after refocusing, put the cursor at the end instead of selecting all
    bool input_active_ = false;
    bool any_anim_visible_ = false;
    int context_msg_ = -1;
    bool chat_at_bottom_ = true;  // the message list was following the newest message last frame
    float chat_list_h_ = 0;       // its height then
    int chat_view_id_ = -1;     // view whose chat is shown (follows focus; chat tabs may change it alone)
    int last_tab_active_ = -1;  // chat_view_id_ the tab bar last showed
    int tab_sync_ = 0;  // frames to force the selected chat tab to chat_view_id_
    bool debug_input_ = false;

    // emote / mention suggestions above the chat box
    struct Suggestion {
        std::string text;  // what gets inserted
        std::string provider;
        EmotePtr emote;
    };
    std::vector<Suggestion> sugg_;
    int sugg_sel_ = 0;
    std::string sugg_word_;          // word the list was built for
    std::string cur_word_;           // word currently under the cursor
    int emote_gen_ = 0;              // bumped when an emote set finishes loading
    int sugg_gen_ = -1;              // emote_gen_ the list was built with
    int sugg_start_ = 0, sugg_end_ = 0;  // byte range of that word in the input
    bool sugg_dismissed_ = false;
    std::string sugg_applied_;       // last Tab insertion (Tab again cycles)
    enum class Pending { None, Enter, Tab } sugg_pending_ = Pending::None;
    bool suggestions_visible() const;

    bool debug_chat_pending_ = false;
    bool debug_controls_ = false;
    void inject_debug_chat();
};
