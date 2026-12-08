#include "app.hpp"

#include <algorithm>
#include <cstdio>
#include <unordered_set>

#include <GLFW/glfw3.h>

#include "http.hpp"
#include "util.hpp"

namespace {
constexpr ImU32 kLiveRed = IM_COL32(235, 4, 0, 255);
constexpr ImU32 kAccent = IM_COL32(145, 70, 255, 255);

void clipped_text(ImDrawList* dl, ImVec2 pos, float max_x, ImU32 col, const std::string& s) {
    dl->PushClipRect(pos, ImVec2(max_x, pos.y + ImGui::GetFontSize() * 1.5f), true);
    dl->AddText(pos, col, s.c_str());
    dl->PopClipRect();
}
}  // namespace

App::App(GLFWwindow* win, Config& cfg) : win_(win), cfg_(cfg) {
    base_style_ = ImGui::GetStyle();
    apply_style();
    cfg_.layout = std::clamp(cfg_.layout, 0, LayoutCount - 1);

    std::string perr;
    proxy_ok_ = proxy_.start(perr);
    if (!proxy_ok_) fprintf(stderr, "ad-block proxy unavailable: %s\n", perr.c_str());

    chat_.on_message = [this](const IrcMessage& m) { on_irc(m); };
    chat_.on_status = [this](const std::string& s) { chat_status_ = s; };

    snprintf(client_id_buf_, sizeof client_id_buf_, "%s", cfg_.client_id.c_str());
    load_global_emotes();
    check_auth(true);
}

App::~App() { shutdown(); }

void App::shutdown() {
    static bool done = false;
    if (done) return;
    done = true;
    save_session();
    http_abort_all();
    proxy_.stop();
    chat_.stop();
    pool_.shutdown();
    for (auto& v : views_) v->player->shutdown();
    views_.clear();
    cfg_.save();
}

// ================================================================ auth

void App::check_auth(bool startup) {
    if (cfg_.access_token.empty()) {
        if (startup) {
            chat_.set_credentials("", "");
            chat_.start();
            refresh_channels();
        }
        return;
    }
    auth_checking_ = true;
    std::string tok = cfg_.access_token, ref = cfg_.refresh_token, cid = cfg_.client_id;
    pool_.submit([=, this] {
        twitch::TokenInfo ti;
        std::string err, access = tok, refresh = ref;
        bool ok = twitch::validate_token(access, ti, err);
        if (!ok && err == "invalid" && !refresh.empty() && !cid.empty()) {
            std::string a2, r2;
            if (twitch::refresh_token(cid, refresh, a2, r2, err)) {
                access = a2;
                refresh = r2.empty() ? refresh : r2;
                ok = twitch::validate_token(access, ti, err);
            }
        }
        mq_.post([=, this] {
            auth_checking_ = false;
            if (ok) {
                cfg_.access_token = access;
                cfg_.refresh_token = refresh;
                cfg_.login = ti.login;
                cfg_.user_id = ti.user_id;
                token_client_id_ = ti.client_id;
                auth_error_.clear();
                cfg_.save();
            } else if (err == "invalid") {
                cfg_.access_token.clear();
                cfg_.refresh_token.clear();
                cfg_.login.clear();
                cfg_.user_id.clear();
                cfg_.save();
                auth_error_ = "Your Twitch session expired. Please sign in again.";
            } else {
                // Network trouble: keep the token and try to use it anyway.
                auth_error_ = "Could not verify sign-in: " + err;
                token_client_id_ = cfg_.client_id;
            }
            chat_.set_credentials(cfg_.login, cfg_.access_token);
            chat_.start();
            refresh_channels();
        });
    });
}

void App::apply_token(const std::string& access, const std::string& refresh) {
    login_error_.clear();
    auth_checking_ = true;
    pool_.submit([=, this] {
        twitch::TokenInfo ti;
        std::string err;
        bool ok = twitch::validate_token(access, ti, err);
        mq_.post([=, this] {
            auth_checking_ = false;
            if (!ok) {
                login_error_ = err == "invalid" ? "Twitch rejected that token." : "Could not verify token: " + err;
                return;
            }
            cfg_.access_token = access;
            cfg_.refresh_token = refresh;
            cfg_.login = ti.login;
            cfg_.user_id = ti.user_id;
            token_client_id_ = ti.client_id;
            auth_error_.clear();
            reauth_tried_ = false;
            cfg_.save();
            chat_.set_credentials(cfg_.login, cfg_.access_token);
            show_login_ = false;
            token_buf_[0] = 0;
            next_refresh_ = 0;  // refresh followed list now
        });
    });
}

void App::sign_out() {
    std::string tok = cfg_.access_token, cid = token_client_id_;
    if (!tok.empty() && !cid.empty()) {
        pool_.submit([tok, cid] {
            http_do({"POST",
                     "https://id.twitch.tv/oauth2/revoke",
                     {"Content-Type: application/x-www-form-urlencoded"},
                     form_encode({{"client_id", cid}, {"token", tok}}),
                     10});
        });
    }
    cfg_.access_token.clear();
    cfg_.refresh_token.clear();
    cfg_.login.clear();
    cfg_.user_id.clear();
    token_client_id_.clear();
    followed_live_.clear();
    cfg_.save();
    chat_.set_credentials("", "");
}

void App::start_device_flow() {
    std::string cid = trim(client_id_buf_);
    if (cid.empty()) {
        login_error_ = "Enter your app's Client ID first.";
        return;
    }
    cfg_.client_id = cid;
    cfg_.save();
    login_error_.clear();
    dc_inflight_ = true;
    pool_.submit([=, this] {
        twitch::DeviceCode dc;
        std::string err;
        bool ok = twitch::start_device_flow(cid, dc, err);
        mq_.post([=, this] {
            dc_inflight_ = false;
            if (!ok) {
                login_error_ = "Could not start sign-in: " + err;
                return;
            }
            dc_ = dc;
            dc_active_ = true;
            dc_next_poll_ = now_seconds() + dc.interval;
            dc_expires_ = now_seconds() + dc.expires_in;
            open_url(dc.verification_uri);
        });
    });
}

void App::poll_device_flow() {
    if (!dc_active_ || dc_inflight_ || now_seconds() < dc_next_poll_) return;
    if (now_seconds() > dc_expires_) {
        dc_active_ = false;
        login_error_ = "The sign-in code expired. Start again.";
        return;
    }
    dc_inflight_ = true;
    std::string cid = cfg_.client_id, code = dc_.device_code;
    pool_.submit([=, this] {
        std::string access, refresh, err;
        auto r = twitch::poll_device_flow(cid, code, access, refresh, err);
        mq_.post([=, this] {
            dc_inflight_ = false;
            if (!dc_active_) return;  // cancelled meanwhile
            switch (r) {
            case twitch::PollResult::Pending: dc_next_poll_ = now_seconds() + dc_.interval; break;
            case twitch::PollResult::SlowDown:
                dc_.interval += 5;
                dc_next_poll_ = now_seconds() + dc_.interval;
                break;
            case twitch::PollResult::Success:
                dc_active_ = false;
                apply_token(access, refresh);
                break;
            case twitch::PollResult::Failed:
                dc_active_ = false;
                login_error_ = "Sign-in failed: " + err;
                break;
            }
        });
    });
}

// ================================================================ channels & views

void App::refresh_channels() {
    if (refresh_inflight_) return;
    std::vector<std::string> logins = cfg_.favorites;
    for (auto& v : views_)
        if (!v->channel.empty() && !is_debug_channel(v->channel) && !is_favorite(v->channel)) logins.push_back(v->channel);
    refresh_inflight_ = true;
    next_refresh_ = now_seconds() + std::clamp(cfg_.refresh_interval, 15, 600);
    auto a = auth();
    std::string uid = cfg_.user_id;
    pool_.submit([=, this] {
        std::vector<twitch::ChannelInfo> chans, followed;
        std::string err, ferr;
        bool ok = twitch::fetch_channels(logins, a, chans, err);
        bool fok = false;
        if (a.valid() && !uid.empty()) fok = twitch::fetch_followed_live(a, uid, followed, ferr);
        mq_.post([=, this] {
            refresh_inflight_ = false;
            refresh_error_ = ok ? std::string() : err;
            if (ok)
                for (auto& c : chans) info_[c.login] = c;
            if (fok) {
                followed_live_ = followed;
                std::sort(followed_live_.begin(), followed_live_.end(),
                          [](auto& x, auto& y) { return x.viewers > y.viewers; });
                for (auto& f : followed_live_) {
                    auto& i = info_[f.login];
                    if (i.login.empty()) i = f;
                }
            }
            for (auto& v : views_) {
                auto it = info_.find(v->channel);
                if (it == info_.end()) continue;
                // A channel we're on came back online: start it.
                if (v->offline && !v->resolving && it->second.live) resolve_stream(*v);
            }
            for (auto& [ch, r] : rooms_) {
                auto it = info_.find(ch);
                if (r->channel_id.empty() && it != info_.end() && !it->second.id.empty()) {
                    r->channel_id = it->second.id;
                    load_channel_emotes(*r, r->channel_id);
                }
            }
        });
    });
}

StreamView* App::find_view(int id) {
    for (auto& v : views_)
        if (v->id == id) return v.get();
    return nullptr;
}

StreamView* App::view_for_channel(const std::string& login) {
    for (auto& v : views_)
        if (v->channel == login) return v.get();
    return nullptr;
}

ChatRoom* App::room_for(const std::string& channel) {
    auto it = rooms_.find(channel);
    return it == rooms_.end() ? nullptr : it->second.get();
}

// The room whose chat is shown: the chosen chat tab, or the focused stream's.
ChatRoom* App::active_room() {
    StreamView* v = find_view(chat_view_id_);
    if (!v) v = active_view();
    return v ? room_for(v->channel) : nullptr;
}

ChatRoom& App::ensure_room(const std::string& channel) {
    auto& r = rooms_[channel];
    if (!r) {
        r = std::make_unique<ChatRoom>();
        r->channel = channel;
        add_system(*r, "Joining #" + shown_name(channel) + "...");
        if (auto it = info_.find(channel); it != info_.end() && !it->second.id.empty()) {
            r->channel_id = it->second.id;
            load_channel_emotes(*r, r->channel_id);
        }
    }
    return *r;
}

// Make the chat rooms and the IRC joins match the channels on screen.
void App::sync_rooms() {
    std::vector<std::string> chans;
    for (auto& v : views_)
        if (!v->channel.empty() && std::find(chans.begin(), chans.end(), v->channel) == chans.end())
            chans.push_back(v->channel);
    for (auto& c : chans) ensure_room(c);
    for (auto it = rooms_.begin(); it != rooms_.end();) {
        if (std::find(chans.begin(), chans.end(), it->first) == chans.end())
            it = rooms_.erase(it);
        else
            ++it;
    }
    std::vector<std::string> irc;
    for (auto& c : chans)
        if (!is_debug_channel(c)) irc.push_back(c);
    chat_.set_channels(irc);
}

StreamView* App::add_view(const std::string& login, bool resolve) {
    if ((int)views_.size() >= kMaxViews) return nullptr;
    auto v = std::make_unique<StreamView>();
    v->id = next_view_id_++;
    v->player = std::make_unique<Player>();
    if (!v->player->init(win_, cfg_.hwdec, v->player_error))
        fprintf(stderr, "player: %s\n", v->player_error.c_str());
    else
        mpv_option_errors_ = v->player->apply_options(cfg_.buffer_mb, cfg_.mpv_options);
    v->volume = cfg_.volume;
    v->muted = cfg_.muted;
    int id = v->id;
    v->player->on_ended = [this, id](const std::string& err) {
        StreamView* v = find_view(id);
        if (!v || v->channel.empty()) return;
        if (v->retries < 3) {
            v->status = "Stream interrupted, retrying...";
            v->retry_at = now_seconds() + 3.0;
        } else {
            v->status = err.empty() ? "Stream ended" : "Playback error: " + err;
        }
    };
    float k = 0.05f * float(views_.size() % 6);  // cascade new tiles in the Free layout
    v->free_rect = ImVec4(0.04f + k, 0.04f + k, 0.48f, 0.48f);
    StreamView* raw = v.get();
    views_.push_back(std::move(v));
    set_view_channel(*raw, login, resolve);
    set_active(raw->id);
    return raw;
}

void App::set_view_channel(StreamView& v, const std::string& login, bool resolve) {
    v.channel = login;
    v.retries = 0;
    v.retry_at = 0;
    v.offline = false;
    v.status.clear();
    sync_rooms();
    if (!is_debug_channel(login) && info_.find(login) == info_.end()) next_refresh_ = 0;  // fetch its metadata
    if (resolve) resolve_stream(v);
    if (v.id == active_id_) set_active(v.id);  // refresh title
}

void App::close_view(int id) {
    auto it = std::find_if(views_.begin(), views_.end(), [&](auto& v) { return v->id == id; });
    if (it == views_.end()) return;
    (*it)->player->shutdown();
    proxy_.remove_stream(id);
    views_.erase(it);
    if (active_id_ == id) active_id_ = views_.empty() ? -1 : views_.front()->id;
    if (active_id_ >= 0) set_active(active_id_);
    if (views_.empty()) glfwSetWindowTitle(win_, "Twitch Viewer");
    sync_rooms();
}

void App::set_active(int id) {
    active_id_ = id;
    chat_view_id_ = id;  // the chat follows the focused stream
    for (auto& v : views_) apply_audio(*v);
    if (StreamView* v = active_view()) {
        std::string title = shown_name(v->channel) + " - Twitch Viewer";
        glfwSetWindowTitle(win_, title.c_str());
    }
}

void App::apply_audio(StreamView& v) {
    bool mute = v.muted || (cfg_.audio_follows_focus && views_.size() > 1 && v.id != active_id_);
    v.player->set_muted(mute);
    v.player->set_volume(v.volume);
}

void App::watch(const std::string& login_in) {
    std::string login = normalize_login(login_in);
    if (login.empty()) return;
    if (StreamView* v = view_for_channel(login)) {
        set_active(v->id);
        if (v->offline || (!v->player->active() && !v->resolving)) resolve_stream(*v);
        return;
    }
    if (StreamView* v = active_view()) {
        set_view_channel(*v, login);
        return;
    }
    add_view(login);
}

void App::watch_new(const std::string& login_in) {
    std::string login = normalize_login(login_in);
    if (login.empty()) return;
    if (StreamView* v = view_for_channel(login)) {
        set_active(v->id);
        return;
    }
    if ((int)views_.size() >= kMaxViews) {
        watch(login);
        return;
    }
    add_view(login);
}

void App::resolve_stream(StreamView& v) {
    if (v.channel.empty() || is_debug_channel(v.channel)) return;
    int seq = ++v.seq;
    int id = v.id;
    v.resolving = true;
    v.offline = false;
    v.status.clear();
    v.variants.clear();
    v.variant_idx = -1;
    v.player->stop();
    std::string login = v.channel;
    pool_.submit([=, this] {
        std::vector<twitch::StreamVariant> list;
        std::string err;
        bool ok = twitch::fetch_stream_variants(login, list, err);
        mq_.post([=, this] {
            StreamView* v = find_view(id);
            if (!v || v->seq != seq) return;  // closed or switched meanwhile
            v->resolving = false;
            if (!ok) {
                if (err == "offline") {
                    v->offline = true;
                    v->status = login + " is offline";
                } else {
                    v->status = "Could not load stream: " + err;
                }
                return;
            }
            v->variants = list;
            int idx = 0;
            for (int i = 0; i < (int)list.size(); i++)
                if (list[i].group == cfg_.quality) idx = i;
            play_variant(*v, idx);
        });
    });
}

void App::play_variant(StreamView& v, int idx) {
    if (idx < 0 || idx >= (int)v.variants.size()) return;
    v.variant_idx = idx;
    const auto& var = v.variants[idx];
    if (v.id == active_id_) cfg_.quality = var.group;
    v.status.clear();
    v.player->load(cfg_.block_ads && proxy_ok_ ? proxy_.set_stream(v.id, v.channel, var.group, var.url) : var.url);
    apply_audio(v);
}

bool App::is_favorite(const std::string& login) const {
    return std::find(cfg_.favorites.begin(), cfg_.favorites.end(), login) != cfg_.favorites.end();
}

void App::add_favorite(const std::string& login_in) {
    std::string login = normalize_login(login_in);
    if (login.empty() || is_favorite(login)) return;
    cfg_.favorites.push_back(login);
    cfg_.save();
    next_refresh_ = 0;
}

void App::remove_favorite(const std::string& login) {
    std::erase(cfg_.favorites, login);
    cfg_.save();
}

void App::save_session() {
    cfg_.session.clear();
    cfg_.free_rects.clear();
    cfg_.session_audio.clear();
    for (auto& v : views_) {
        if (v->channel.empty() || is_debug_channel(v->channel)) continue;
        cfg_.session.push_back(v->channel);
        cfg_.free_rects.push_back({v->free_rect.x, v->free_rect.y, v->free_rect.z, v->free_rect.w});
        cfg_.session_audio.push_back({v->volume, v->muted ? 1 : 0});
    }
}

void App::restore_session() {
    if (!cfg_.restore_session) return;
    auto channels = cfg_.session;
    auto rects = cfg_.free_rects;
    auto audio = cfg_.session_audio;
    int first = -1;
    for (size_t i = 0; i < channels.size(); i++) {
        StreamView* v = add_view(channels[i]);
        if (!v) break;
        if (first < 0) first = v->id;
        if (i < rects.size() && rects[i].size() == 4)
            v->free_rect = ImVec4(rects[i][0], rects[i][1], rects[i][2], rects[i][3]);
        if (i < audio.size() && audio[i].size() == 2) {
            v->volume = std::clamp(audio[i][0], 0, 100);
            v->muted = audio[i][1] != 0;
            apply_audio(*v);
        }
    }
    if (first >= 0) set_active(first);
}

void App::toggle_fullscreen() {
    if (!fullscreen_) {
        glfwGetWindowPos(win_, &saved_x_, &saved_y_);
        glfwGetWindowSize(win_, &saved_w_, &saved_h_);
        GLFWmonitor* mon = glfwGetPrimaryMonitor();
        const GLFWvidmode* mode = mon ? glfwGetVideoMode(mon) : nullptr;
        if (!mode) return;
        glfwSetWindowMonitor(win_, mon, 0, 0, mode->width, mode->height, mode->refreshRate);
        fullscreen_ = true;
    } else {
        glfwSetWindowMonitor(win_, nullptr, saved_x_, saved_y_, saved_w_, saved_h_, 0);
        fullscreen_ = false;
    }
}

void App::apply_style() {
    float s = std::clamp(cfg_.ui_scale, 0.5f, 3.0f);
    if (s == applied_scale_) return;
    applied_scale_ = s;
    ImGuiStyle st = base_style_;
    st.ScaleAllSizes(s);
    st.FontScaleMain = s;
    ImGui::GetStyle() = st;
}

// ================================================================ frame

void App::update() {
    if (pending_close_ >= 0) {
        close_view(pending_close_);
        pending_close_ = -1;
    }
    if (pending_swap_a_ >= 0) {
        auto ia = std::find_if(views_.begin(), views_.end(), [&](auto& v) { return v->id == pending_swap_a_; });
        auto ib = std::find_if(views_.begin(), views_.end(), [&](auto& v) { return v->id == pending_swap_b_; });
        if (ia != views_.end() && ib != views_.end()) std::iter_swap(ia, ib);
        pending_swap_a_ = pending_swap_b_ = -1;
    }
    mq_.drain();
    for (auto& v : views_) v->player->process_events();
    apply_style();
    double now = now_seconds();
    for (auto& v : views_) {
        if (v->player->has_frame()) v->retries = 0;
        if (v->retry_at > 0 && now >= v->retry_at) {
            v->retry_at = 0;
            v->retries++;
            resolve_stream(*v);
        }
    }
    if (debug_chat_pending_ && !stv_global_.empty()) inject_debug_chat();
    pump_badge_lookups();
    if (!auth_checking_ && !tw_global_loaded_ && !tw_global_inflight_ && now >= tw_global_retry_)
        load_twitch_badges_global();
    if (!auth_checking_ && now >= next_refresh_ && !refresh_inflight_) refresh_channels();
    poll_device_flow();
}

double App::wait_timeout() const {
    if (any_anim_visible_) return 1.0 / 30.0;
    for (auto& v : views_)
        if (v->resolving || v->player->buffering()) return 1.0 / 30.0;
    return 0.5;
}

void App::render_video() {
    for (auto& v : views_) v->player->render();
}

void App::after_swap() {
    for (auto& v : views_) v->player->report_swap();
}

void App::draw() {
    ImGuiIO& io = ImGui::GetIO();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(3);

    bool sidebar = cfg_.show_sidebar && !fullscreen_;
    bool chat = cfg_.show_chat;
    char id[32];
    snprintf(id, sizeof id, "##layout%d%d", (int)sidebar, (int)chat);
    float h = ImGui::GetContentRegionAvail().y;
    float s = cfg_.ui_scale;

    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0, 0));
    if (ImGui::BeginTable(id, 1 + sidebar + chat,
                          ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_NoPadOuterX,
                          ImVec2(0, h))) {
        if (sidebar) ImGui::TableSetupColumn("sidebar", ImGuiTableColumnFlags_WidthFixed, 250 * s);
        ImGui::TableSetupColumn("video", ImGuiTableColumnFlags_WidthStretch);
        if (chat) ImGui::TableSetupColumn("chat", ImGuiTableColumnFlags_WidthFixed, 360 * s);
        ImGui::TableNextRow(0, h);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8 * s, 8 * s));
        if (sidebar) {
            ImGui::TableNextColumn();
            ImGui::BeginChild("##sidebar", ImVec2(0, h), ImGuiChildFlags_AlwaysUseWindowPadding);
            draw_sidebar();
            ImGui::EndChild();
        }
        ImGui::TableNextColumn();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::BeginChild("##video", ImVec2(0, h), 0, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        draw_video_area();
        ImGui::EndChild();
        ImGui::PopStyleVar();
        if (chat) {
            ImGui::TableNextColumn();
            ImGui::BeginChild("##chat", ImVec2(0, h), ImGuiChildFlags_AlwaysUseWindowPadding,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            draw_chat();
            ImGui::EndChild();
        }
        ImGui::PopStyleVar();
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
    ImGui::End();

    draw_login_window();
    draw_settings_window();

    // Keyboard shortcuts
    if (ImGui::IsKeyPressed(ImGuiKey_F11, false) ||
        (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F, false)))
        toggle_fullscreen();
    if (fullscreen_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) toggle_fullscreen();
    if (!io.WantTextInput) {
        StreamView* v = active_view();
        if (v && ImGui::IsKeyPressed(ImGuiKey_M, false)) {
            v->muted = !v->muted;
            apply_audio(*v);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_C, false)) cfg_.show_chat = !cfg_.show_chat;
        if (v && ImGui::IsKeyPressed(ImGuiKey_Space, false) && v->player->active())
            v->player->set_paused(!v->player->paused());
        // 1-9 focus a view
        for (int i = 0; i < (int)views_.size() && i < 9; i++)
            if (ImGui::IsKeyPressed(ImGuiKey(ImGuiKey_1 + i), false)) set_active(views_[i]->id);
    }
}

// Channel for the next test view. TV_DEBUG_NAMES=a,b,c names them in order (for screenshots).
std::string App::next_debug_channel() {
    static std::vector<std::string> names = split(getenv("TV_DEBUG_NAMES") ? getenv("TV_DEBUG_NAMES") : "", ',');
    static size_t next = 0;
    size_t i = next++;
    return i < names.size() && !names[i].empty() ? "debug:" + names[i] : "debug:" + std::to_string(next_view_id_);
}

void App::debug_play(const std::string& path) {
    if (StreamView* v = add_view(next_debug_channel(), false)) {
        v->player->load(path);
    }
}

void App::debug_play_hls(const std::string& url) {
    // Empty login: the proxy filters ads but doesn't ask Twitch for backup streams.
    if (StreamView* v = add_view(next_debug_channel(), false)) v->player->load(proxy_.set_stream(v->id, "", "chunked", url));
}

void App::debug_irc(const std::string& path) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return;
    if (!active_view()) add_view("debug:" + std::to_string(next_view_id_), false);
    std::string channel = active_view()->channel;
    char line[8192];
    while (fgets(line, sizeof line, f)) {
        std::string l = line;
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        if (l.empty()) continue;
        IrcMessage m = parse_irc(l);
        if (!m.params.empty() && m.params[0].size() > 1 && m.params[0][0] == '#') m.params[0] = "#" + channel;
        on_irc(m);
    }
    fclose(f);
}

void App::inject_debug_chat() {
    debug_chat_pending_ = false;
    if (!active_view()) add_view("debug:" + std::to_string(next_view_id_), false);
    std::string channel = active_view()->channel;
    std::vector<std::string> names, zw;
    for (auto& [n, e] : stv_global_) (e->zero_width ? zw : names).push_back(n);
    std::sort(names.begin(), names.end());
    auto nm = [&](size_t i) { return names.empty() ? std::string("none") : names[i % names.size()]; };
    std::string zwn = zw.empty() ? "" : " " + zw[0];
    std::vector<std::pair<std::string, std::string>> lines = {
        {"alice", nm(0) + " hello chat " + nm(1) + zwn + " this is a test " + nm(2)},
        {"bob", "emoji: \xF0\x9F\x98\x80 \xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD flag \xF0\x9F\x87\xAF\xF0\x9F\x87\xB5 dev \xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x92\xBB done"},
        {"carol", "check https://example.com/some/path and aVeryLongWordWithoutSpaces_aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa end"},
        {"dave", "Kappa twitch emote then " + nm(3) + " " + nm(4) + " " + nm(5) + " " + nm(6) + " " + nm(7)},
        {"erin", "\x01" "ACTION does an action message\x01"},
        {"frank", "CJK test \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4 symbols \xE2\x98\x85 \xE2\x86\x92"},
    };
    int i = 0;
    for (auto& [user, text] : lines) {
        IrcMessage m;
        m.command = "PRIVMSG";
        m.prefix = user + "!" + user + "@" + user + ".tmi.twitch.tv";
        m.params = {"#" + channel, text};
        m.tags["display-name"] = user;
        m.tags["id"] = std::to_string(i++);
        if (user == "dave") m.tags["emotes"] = "25:0-4";
        if (user == "bob") m.tags["color"] = "#1E90FF";
        on_irc(m);
    }
    IrcMessage n;
    n.command = "USERNOTICE";
    n.params = {"#" + channel};
    n.tags["system-msg"] = "gina subscribed at Tier 1. They've subscribed for 12 months!";
    n.tags["login"] = "gina";
    on_irc(n);
}

// ================================================================ sidebar

void App::draw_sidebar() {
    // Account
    if (auth_checking_) {
        ImGui::TextDisabled("Checking sign-in...");
    } else if (!cfg_.login.empty()) {
        ImGui::Text("Signed in as");
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kAccent), "%s", cfg_.login.c_str());
    } else {
        ImGui::TextDisabled("Not signed in (chat is read-only)");
    }
    if (ImGui::Button(cfg_.login.empty() ? "Sign in" : "Account")) show_login_ = true;
    ImGui::SameLine();
    if (ImGui::Button("Settings")) show_settings_ = true;
    if (!auth_error_.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", auth_error_.c_str());

    ImGui::Spacing();
    ImGui::SetNextItemWidth(-FLT_MIN);
    bool enter = ImGui::InputTextWithHint("##add", "Channel name or URL", add_buf_, sizeof add_buf_,
                                          ImGuiInputTextFlags_EnterReturnsTrue);
    float bw = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    if (ImGui::Button("Watch", ImVec2(bw, 0)) || enter) {
        watch(add_buf_);
        add_buf_[0] = 0;
    }
    ImGui::SameLine();
    if (ImGui::Button("Add favorite", ImVec2(bw, 0))) {
        add_favorite(add_buf_);
        add_buf_[0] = 0;
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Favorites");

    ImGui::BeginChild("##favlist", ImVec2(0, 0));
    if (cfg_.favorites.empty())
        ImGui::TextDisabled("No favorites yet.\nType a channel above and\nclick \"Add favorite\".");

    std::vector<int> order(cfg_.favorites.size());
    for (size_t i = 0; i < order.size(); i++) order[i] = (int)i;
    if (cfg_.live_first) {
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            auto ia = info_.find(cfg_.favorites[a]), ib = info_.find(cfg_.favorites[b]);
            bool la = ia != info_.end() && ia->second.live, lb = ib != info_.end() && ib->second.live;
            return la > lb;
        });
    }

    int pending_action = 0;  // 1 remove, 2 up, 3 down, 4 add
    std::string pending_login;
    int pending_index = -1;
    for (int idx : order) {
        int action = 0;
        std::string login = cfg_.favorites[idx];
        draw_channel_row(login, true, idx, (int)cfg_.favorites.size(), action);
        if (action) {
            pending_action = action;
            pending_login = login;
            pending_index = idx;
        }
    }

    if (!cfg_.login.empty()) {
        bool header = false;
        for (auto& f : followed_live_) {
            if (is_favorite(f.login)) continue;
            if (!header) {
                ImGui::Spacing();
                ImGui::SeparatorText("Followed & live");
                header = true;
            }
            int action = 0;
            draw_channel_row(f.login, false, -1, 0, action);
            if (action) {
                pending_action = action;
                pending_login = f.login;
            }
        }
    }
    if (!refresh_error_.empty()) {
        ImGui::Spacing();
        ImGui::TextDisabled("(status update failed)");
        ImGui::SetItemTooltip("%s", refresh_error_.c_str());
    }
    ImGui::EndChild();

    switch (pending_action) {
    case 1: remove_favorite(pending_login); break;
    case 2:
        if (pending_index > 0) std::swap(cfg_.favorites[pending_index], cfg_.favorites[pending_index - 1]);
        cfg_.save();
        break;
    case 3:
        if (pending_index + 1 < (int)cfg_.favorites.size())
            std::swap(cfg_.favorites[pending_index], cfg_.favorites[pending_index + 1]);
        cfg_.save();
        break;
    case 4: add_favorite(pending_login); break;
    default: break;
    }
}

bool App::draw_channel_row(const std::string& login, bool fav, int fav_index, int fav_count, int& action) {
    ImGui::PushID(login.c_str());
    const twitch::ChannelInfo* ci = nullptr;
    if (auto it = info_.find(login); it != info_.end()) ci = &it->second;
    bool live = ci && ci->live;

    float line = ImGui::GetTextLineHeight();
    float row_h = line * 2 + 6 * cfg_.ui_scale;
    bool clicked = ImGui::Selectable("##row", view_for_channel(login) != nullptr, 0, ImVec2(0, row_h));
    // Click: watch in the focused view. Ctrl+click or middle-click: open in an additional view.
    if (clicked) ImGui::GetIO().KeyCtrl ? watch_new(login) : watch(login);
    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) watch_new(login);
    ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();

    if (ImGui::BeginPopupContextItem("##ctx")) {
        if (ImGui::MenuItem("Watch")) watch(login);
        if (ImGui::MenuItem("Watch in new view", "Ctrl+click", false, (int)views_.size() < kMaxViews))
            watch_new(login);
        if (fav) {
            if (ImGui::MenuItem("Move up", nullptr, false, fav_index > 0)) action = 2;
            if (ImGui::MenuItem("Move down", nullptr, false, fav_index + 1 < fav_count)) action = 3;
            if (ImGui::MenuItem("Remove from favorites")) action = 1;
        } else if (ImGui::MenuItem("Add to favorites")) {
            action = 4;
        }
        if (ImGui::MenuItem("Open on twitch.tv")) open_url("https://www.twitch.tv/" + login);
        ImGui::EndPopup();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort) && ci && (live || !ci->title.empty())) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24);
        ImGui::TextUnformatted(ci->title.c_str());
        if (live) ImGui::TextDisabled("%s  -  %s viewers", ci->game.c_str(), format_count(ci->viewers).c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    float pad = 3 * cfg_.ui_scale;
    float av = row_h - pad * 2;
    ImVec2 ap(a.x + pad, a.y + pad);
    std::shared_ptr<Image> img;
    if (ci && !ci->avatar_url.empty()) img = images_.get(ci->avatar_url);
    ImU32 dim = live ? IM_COL32_WHITE : IM_COL32(255, 255, 255, 110);
    if (img && img->ready())
        dl->AddImageRounded(img->frame(0), ap, ap + ImVec2(av, av), ImVec2(0, 0), ImVec2(1, 1), dim, av * 0.5f);
    else
        dl->AddCircleFilled(ap + ImVec2(av * 0.5f, av * 0.5f), av * 0.5f, IM_COL32(80, 80, 90, 255));

    float tx = ap.x + av + 6 * cfg_.ui_scale;
    std::string name = ci && !ci->display_name.empty() ? ci->display_name : login;
    std::string right;
    if (live) right = format_count(ci->viewers);
    float rw = right.empty() ? 0 : ImGui::CalcTextSize(right.c_str()).x;
    float dot = line * 0.3f;
    float right_x = b.x - pad - rw;
    if (live) {
        dl->AddCircleFilled(ImVec2(right_x - dot - 4, a.y + pad + line * 0.5f), dot, kLiveRed);
        dl->AddText(ImVec2(right_x, a.y + pad), IM_COL32(200, 200, 200, 255), right.c_str());
    }
    clipped_text(dl, ImVec2(tx, a.y + pad), (live ? right_x - dot * 2 - 8 : b.x - pad),
                 live ? IM_COL32_WHITE : IM_COL32(170, 170, 170, 255), name);
    std::string sub = live ? ci->game : "Offline";
    if (live && sub.empty()) sub = ci->title;
    clipped_text(dl, ImVec2(tx, a.y + pad + line), b.x - pad, IM_COL32(140, 140, 150, 255), sub);

    ImGui::PopID();
    return clicked;
}

// ================================================================ windows

void App::draw_login_window() {
    if (!show_login_) return;
    float s = cfg_.ui_scale;
    ImGui::SetNextWindowSize(ImVec2(460 * s, 0), ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::Begin("Twitch account", &show_login_, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::End();
        return;
    }
    ImGui::PushTextWrapPos(0);

    if (!cfg_.login.empty()) {
        ImGui::Text("Signed in as %s", cfg_.login.c_str());
        ImGui::Spacing();
        if (ImGui::Button("Sign out")) sign_out();
    } else if (dc_active_) {
        ImGui::TextUnformatted("Approve this app on Twitch. A browser tab should have opened; if not, open the link "
                               "below on any device and enter the code.");
        ImGui::Spacing();
        ImGui::TextDisabled("Code:");
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 2.0f);
        ImGui::TextUnformatted(dc_.user_code.c_str());
        ImGui::PopFont();
        if (ImGui::TextLink("twitch.tv/activate")) open_url(dc_.verification_uri);
        ImGui::SameLine();
        if (ImGui::SmallButton("Copy code")) ImGui::SetClipboardText(dc_.user_code.c_str());
        ImGui::Spacing();
        ImGui::TextDisabled("Waiting for approval...");
        if (ImGui::Button("Cancel")) dc_active_ = false;
    } else {
        ImGui::TextUnformatted(
            "Sign in to send chat messages and see which channels you follow are live. Watching and reading chat work "
            "without signing in.");
        ImGui::SeparatorText("Sign in with Twitch");
        ImGui::TextUnformatted("This uses your own Twitch app's Client ID. One-time setup:");
        ImGui::BulletText("Open the Twitch developer console and click \"Register Your Application\".");
        ImGui::BulletText("OAuth Redirect URL: http://localhost");
        ImGui::BulletText("Client Type: Public");
        ImGui::BulletText("Copy the Client ID it shows you into the box below.");
        if (ImGui::TextLink("Open dev.twitch.tv/console/apps")) open_url("https://dev.twitch.tv/console/apps");
        ImGui::Spacing();
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##cid", "Client ID", client_id_buf_, sizeof client_id_buf_);
        ImGui::BeginDisabled(dc_inflight_ || auth_checking_);
        if (ImGui::Button("Sign in")) start_device_flow();
        ImGui::EndDisabled();

        ImGui::SeparatorText("Or paste an access token");
        ImGui::TextDisabled("A user token with the chat:read and chat:edit scopes.");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##tok", "oauth token", token_buf_, sizeof token_buf_, ImGuiInputTextFlags_Password);
        ImGui::BeginDisabled(auth_checking_ || token_buf_[0] == 0);
        if (ImGui::Button("Use token")) {
            std::string t = trim(token_buf_);
            if (t.rfind("oauth:", 0) == 0) t = t.substr(6);
            apply_token(t, "");
        }
        ImGui::EndDisabled();
    }
    if (auth_checking_) ImGui::TextDisabled("Verifying...");
    if (!login_error_.empty()) ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "%s", login_error_.c_str());
    ImGui::PopTextWrapPos();
    ImGui::End();
}

void App::draw_settings_window() {
    if (!show_settings_) return;
    float s = cfg_.ui_scale;
    ImGui::SetNextWindowSize(ImVec2(640 * s, 560 * s), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    bool open = show_settings_;
    Config before = cfg_;
    if (ImGui::Begin("Settings", &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        if (ImGui::IsWindowAppearing()) {
            snprintf(mpv_options_buf_, sizeof mpv_options_buf_, "%s", cfg_.mpv_options.c_str());
            snprintf(highlight_buf_, sizeof highlight_buf_, "%s", cfg_.highlight_words.c_str());
            snprintf(ignore_buf_, sizeof ignore_buf_, "%s", cfg_.ignored_users.c_str());
        }
        float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
        ImGui::BeginChild("##pages", ImVec2(0, -footer));
        ImGui::PushItemWidth(260 * s);
        if (ImGui::BeginTabBar("##settingstabs", ImGuiTabBarFlags_FittingPolicyScroll)) {
            struct Page { const char* name; void (App::*fn)(); };
            static const Page pages[] = {
                {"General", &App::draw_settings_general},   {"Video", &App::draw_settings_video},
                {"Chat", &App::draw_settings_chat},         {"Emotes & badges", &App::draw_settings_emotes},
                {"Streams", &App::draw_settings_streams},   {"Account", &App::draw_settings_account},
                {"Shortcuts", &App::draw_settings_shortcuts},
            };
            for (int i = 0; i < (int)std::size(pages); i++) {
                const Page& pg = pages[i];
                if (ImGui::BeginTabItem(pg.name, nullptr, settings_tab_req_ == i ? ImGuiTabItemFlags_SetSelected : 0)) {
                    ImGui::Spacing();
                    ImGui::BeginChild("##page");
                    (this->*pg.fn)();
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
            }
            settings_tab_req_ = -1;
            ImGui::EndTabBar();
        }
        ImGui::PopItemWidth();
        ImGui::EndChild();

        ImGui::Separator();
        if (ImGui::Button("Open config folder")) open_url(config_dir());
        ImGui::SameLine();
        if (ImGui::Button("Reset to defaults")) ImGui::OpenPopup("Reset settings?");
        ImGui::SameLine(ImGui::GetWindowWidth() - 90 * s);
        if (ImGui::Button("Close", ImVec2(80 * s, 0))) open = false;
        if (ImGui::BeginPopupModal("Reset settings?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("Put every setting back to its default?\nYour account, favorites and open streams are kept.");
            if (ImGui::Button("Reset", ImVec2(100 * s, 0))) {
                cfg_.reset_preferences();
                mpv_options_buf_[0] = highlight_buf_[0] = ignore_buf_[0] = 0;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(100 * s, 0))) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }
    ImGui::End();
    settings_changed(before);
    if (!open) {
        show_settings_ = false;
        cfg_.save();
    }
}

// Applies whatever the settings window just changed.
void App::settings_changed(const Config& b) {
    const Config& c = cfg_;
    if (b.emotes_7tv != c.emotes_7tv || b.emotes_bttv != c.emotes_bttv || b.emotes_ffz != c.emotes_ffz ||
        b.emoji_images != c.emoji_images) {
        for (auto& [ch, r] : rooms_) rebuild_all_segments(*r);
        emote_gen_++;  // refresh the emote picker
    }
    if (b.show_timestamps != c.show_timestamps || b.timestamp_format != c.timestamp_format ||
        b.show_replies != c.show_replies || b.show_first_msg != c.show_first_msg || b.twitch_badges != c.twitch_badges ||
        b.stv_badges != c.stv_badges || b.emote_height != c.emote_height || b.chat_font_size != c.chat_font_size)
        chat_cfg_gen_++;
    if (b.audio_follows_focus != c.audio_follows_focus)
        for (auto& v : views_) apply_audio(*v);
    if (b.block_ads != c.block_ads)
        for (auto& v : views_)
            if (v->variant_idx >= 0) play_variant(*v, v->variant_idx);
    if (b.buffer_mb != c.buffer_mb || b.mpv_options != c.mpv_options) {
        mpv_option_errors_.clear();
        for (auto& v : views_) mpv_option_errors_ = v->player->apply_options(c.buffer_mb, c.mpv_options);
    }
    if (b.layout != c.layout || b.refresh_interval != c.refresh_interval) cfg_.save();
}

namespace {
void help(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    ImGui::SetItemTooltip("%s", text);
}
}  // namespace

void App::draw_settings_general() {
    ImGui::SeparatorText("Appearance");
    ImGui::SliderFloat("UI scale", &cfg_.ui_scale, 0.75f, 2.5f, "%.2f");
    ImGui::Checkbox("Show channel list", &cfg_.show_sidebar);
    ImGui::Checkbox("Show chat", &cfg_.show_chat);

    ImGui::SeparatorText("Channel list");
    ImGui::Checkbox("Sort live favorites first", &cfg_.live_first);
    ImGui::SliderInt("Refresh live status every", &cfg_.refresh_interval, 15, 600, "%d s");
    help("How often favorites and followed channels are checked for live status, viewers and titles.");
    if (ImGui::Button("Refresh now")) next_refresh_ = 0;
}

void App::draw_settings_video() {
    ImGui::SeparatorText("Playback");
    static const std::pair<const char*, const char*> qualities[] = {
        {"chunked", "Source (best)"}, {"1080p60", "1080p60"}, {"1080p30", "1080p30"}, {"720p60", "720p60"},
        {"720p30", "720p30"},          {"480p30", "480p"},     {"360p30", "360p"},     {"160p30", "160p"},
        {"audio_only", "Audio only"}};
    const char* cur = cfg_.quality.c_str();
    for (auto& [id, name] : qualities)
        if (cfg_.quality == id) cur = name;
    if (ImGui::BeginCombo("Default quality", cur)) {
        for (auto& [id, name] : qualities)
            if (ImGui::Selectable(name, cfg_.quality == id)) cfg_.quality = id;
        ImGui::EndCombo();
    }
    help("Used when a stream opens. Falls back to Source if the stream doesn't offer it.\n"
         "Picking a quality on the focused stream also changes this.");
    ImGui::SliderInt("Default volume", &cfg_.volume, 0, 100, "%d%%");
    ImGui::Checkbox("Start muted", &cfg_.muted);
    ImGui::SliderFloat("Hide controls after", &cfg_.controls_hide_sec, 1.0f, 10.0f, "%.1f s");

    ImGui::SeparatorText("Ads");
    ImGui::Checkbox("Block ads", &cfg_.block_ads);
    help("During ad breaks, switch to an ad-free backup stream; if none is available,\n"
         "skip the ad and wait for the broadcast to resume.");
    ImGui::BeginDisabled(!cfg_.block_ads);
    ImGui::Checkbox("Show \"Ad blocked\" label on the video", &cfg_.show_ad_badge);
    ImGui::EndDisabled();
    if (!proxy_ok_) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "The ad-block proxy failed to start; ads can't be blocked.");

    ImGui::SeparatorText("Decoding & buffering");
#if defined(_WIN32)
    static const char* hw[] = {"auto-safe", "auto-copy-safe", "d3d11va", "nvdec", "no"};
#elif defined(__APPLE__)
    static const char* hw[] = {"auto-safe", "videotoolbox", "videotoolbox-copy", "no"};
#else
    static const char* hw[] = {"auto-safe", "auto-copy-safe", "vaapi", "nvdec", "vulkan", "no"};
#endif
    if (ImGui::BeginCombo("Hardware decoding", cfg_.hwdec.c_str())) {
        for (auto* h : hw)
            if (ImGui::Selectable(h, cfg_.hwdec == h)) cfg_.hwdec = h;
        ImGui::EndCombo();
    }
    help("\"no\" decodes on the CPU. Takes effect after restarting the app.");
    ImGui::SliderInt("Buffer per stream", &cfg_.buffer_mb, 16, 256, "%d MiB");
    help("How much video mpv keeps in memory per stream.");

    ImGui::TextUnformatted("Extra mpv options");
    help("One option per line, like on the mpv command line without the dashes:\n"
         "  video-sync=display-resample\n  interpolation=yes\n  scale=ewa_lanczossharp\n"
         "Applied to every stream right away. Lines starting with # are ignored.");
    if (ImGui::InputTextMultiline("##mpvopts", mpv_options_buf_, sizeof mpv_options_buf_,
                                  ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 5)))
        ;
    if (ImGui::IsItemDeactivatedAfterEdit()) cfg_.mpv_options = mpv_options_buf_;
    if (!mpv_option_errors_.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "Rejected:\n%s", mpv_option_errors_.c_str());
}

void App::draw_settings_chat() {
    ImGui::SeparatorText("Text");
    ImGui::SliderFloat("Text size", &cfg_.chat_font_size, 10.0f, 30.0f, "%.0f px");
    ImGui::SliderFloat("Space between messages", &cfg_.chat_spacing, 0.0f, 16.0f, "%.0f px");
    ImGui::SliderFloat("Emote height", &cfg_.emote_height, 16.0f, 72.0f, "%.0f px");
    ImGui::Checkbox("Show timestamps", &cfg_.show_timestamps);
    ImGui::BeginDisabled(!cfg_.show_timestamps);
    static const char* fmts[] = {"24-hour (14:05)", "24-hour with seconds (14:05:09)", "12-hour (02:05 PM)"};
    ImGui::Combo("Timestamp format", &cfg_.timestamp_format, fmts, 3);
    ImGui::EndDisabled();

    ImGui::SeparatorText("Messages");
    ImGui::SliderInt("History per channel", &cfg_.chat_history, 100, 5000, "%d messages");
    ImGui::Checkbox("Keep deleted and timed-out messages (greyed out)", &cfg_.show_deleted);
    ImGui::Checkbox("Show what a reply is replying to", &cfg_.show_replies);
    ImGui::Checkbox("Mark first-time chatters", &cfg_.show_first_msg);

    ImGui::SeparatorText("Highlights & ignores");
    ImGui::Checkbox("Highlight messages that mention me", &cfg_.highlight_mentions);
    ImGui::InputTextWithHint("Highlight words", "comma separated", highlight_buf_, sizeof highlight_buf_);
    if (ImGui::IsItemDeactivatedAfterEdit()) cfg_.highlight_words = highlight_buf_;
    help("Messages containing any of these words (any case) get the mention highlight.");
    ImGui::InputTextWithHint("Ignored users", "comma separated logins", ignore_buf_, sizeof ignore_buf_);
    if (ImGui::IsItemDeactivatedAfterEdit()) cfg_.ignored_users = ignore_buf_;
    help("Messages from these users are hidden (e.g. bots). Applies to new messages.");
}

void App::draw_settings_emotes() {
    ImGui::SeparatorText("Emote providers");
    auto count = [&](const EmoteMap& g, EmoteMap ChatRoom::*field) {
        ChatRoom* r = active_room();
        return "(" + std::to_string(g.size()) + " global" + (r ? ", " + std::to_string((r->*field).size()) + " in #" + r->channel : "") + ")";
    };
    ImGui::Checkbox("7TV", &cfg_.emotes_7tv);
    ImGui::SameLine();
    ImGui::TextDisabled("%s", count(stv_global_, &ChatRoom::stv).c_str());
    ImGui::Checkbox("BetterTTV", &cfg_.emotes_bttv);
    ImGui::SameLine();
    ImGui::TextDisabled("%s", count(bttv_global_, &ChatRoom::bttv).c_str());
    ImGui::Checkbox("FrankerFaceZ", &cfg_.emotes_ffz);
    ImGui::SameLine();
    ImGui::TextDisabled("%s", count(ffz_global_, &ChatRoom::ffz).c_str());
    ImGui::Checkbox("Emoji as images (Twemoji)", &cfg_.emoji_images);
    help("Off: emoji are drawn with your system font, which may not have color emoji.");
    ImGui::Checkbox("Animate emotes", &cfg_.animate_emotes);
    help("Off: animated emotes show their first frame (uses less CPU).");

    ImGui::SeparatorText("Badges");
    ImGui::Checkbox("Twitch badges (mod, VIP, subscriber, ...)", &cfg_.twitch_badges);
    ImGui::SameLine();
    ImGui::TextDisabled("(%zu loaded)", tw_badges_global_.size());
    ImGui::Checkbox("7TV badges", &cfg_.stv_badges);

    ImGui::SeparatorText("Emote picker");
    ImGui::Checkbox("Suggest emotes while typing", &cfg_.suggestions);
    ImGui::BeginDisabled(!cfg_.suggestions);
    ImGui::SliderInt("Suggestions shown", &cfg_.suggestion_count, 3, 15);
    ImGui::SliderInt("Start after typing", &cfg_.suggestion_min_chars, 1, 5, "%d characters");
    ImGui::EndDisabled();
}

void App::draw_settings_streams() {
    ImGui::SeparatorText("Multi-stream");
    static const char* layouts[] = {"Grid", "Main + side", "Main + bottom", "Single", "Free (drag & resize)"};
    ImGui::Combo("Layout", &cfg_.layout, layouts, LayoutCount);
    ImGui::Checkbox("Sound only from the focused stream", &cfg_.audio_follows_focus);
    ImGui::SetItemTooltip("Off: every stream plays at its own volume (see Audio in the toolbar)");
    ImGui::Checkbox("Clicking a chat tab also focuses its stream", &cfg_.chat_tab_focuses_stream);
    ImGui::SetItemTooltip("Off: chat tabs only switch the chat; the focused stream (and its sound) stays");
    if (ImGui::Button("Reset tile sizes")) reset_tile_sizes();
    ImGui::Checkbox("Reopen my streams on startup", &cfg_.restore_session);
    ImGui::TextDisabled("%d of %d streams open", (int)views_.size(), kMaxViews);
}

void App::draw_settings_account() {
    ImGui::SeparatorText("Twitch account");
    if (!cfg_.login.empty()) {
        ImGui::Text("Signed in as %s", cfg_.login.c_str());
        ImGui::TextDisabled("Chat: %s", chat_status_.c_str());
        if (ImGui::Button("Sign out")) sign_out();
    } else {
        ImGui::TextUnformatted("Not signed in. Chat is read-only and the followed list is hidden.");
        if (ImGui::Button("Sign in...")) show_login_ = true;
    }
    if (!cfg_.client_id.empty()) ImGui::TextDisabled("App Client ID: %s", cfg_.client_id.c_str());
}

void App::draw_settings_shortcuts() {
    static const char* rows[][2] = {
        {"F / F11 / double-click video", "Fullscreen"},
        {"Esc", "Leave fullscreen"},
        {"M", "Mute focused stream"},
        {"Space", "Pause focused stream"},
        {"C", "Show / hide chat"},
        {"1 - 9", "Focus stream 1-9"},
        {"Mouse wheel over video", "Volume"},
        {"Ctrl+click / middle-click channel", "Open as an additional stream"},
        {"Drag a stream onto another", "Swap them"},
        {"Free layout: drag / corner", "Move / resize"},
        {"Right-click a stream", "Stream menu"},
        {"Emote picker in chat", "Enter/Tab complete, arrows choose, Esc"},
        {"Click a name in chat", "Mention them"},
        {"Right-click a message", "Copy / reply"},
    };
    if (ImGui::BeginTable("##keys", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
        for (auto& r : rows) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(r[0]);
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", r[1]);
        }
        ImGui::EndTable();
    }
}
