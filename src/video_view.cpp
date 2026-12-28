// Video area: toolbar, multi-stream layouts and per-view controls.
#include "app.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "imgui_internal.h"
#include "util.hpp"

namespace {
constexpr ImU32 kAccent = IM_COL32(145, 70, 255, 255);
const char* kLayoutNames[] = {"Grid", "Main + side", "Main + bottom", "Single", "Free (drag & resize)"};

float button_w(const char* label) {
    return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2;
}

constexpr float kMinShare = 0.08f;  // smallest tile, as a share of the row/column being split

// Make w hold n weights summing to 1 (all equal if the count changed).
void fit_weights(std::vector<float>& w, int n) {
    if ((int)w.size() != n) w.assign(n, 1.0f / float(n));
    float sum = 0;
    for (auto& x : w) sum += (x = std::max(x, 0.01f));
    for (auto& x : w) x /= sum;
}

// Offsets and lengths of n segments that share `len` pixels (minus gaps) by weight.
std::vector<std::pair<float, float>> segments(const std::vector<float>& w, float len, float gap) {
    std::vector<std::pair<float, float>> out;
    float avail = len - gap * float(w.size() - 1), at = 0;
    for (float x : w) {
        out.push_back({at, avail * x});
        at += avail * x + gap;
    }
    return out;
}
}  // namespace

// ---------------------------------------------------------------- toolbar

void App::draw_toolbar() {
    float s = cfg_.ui_scale;
    ImGuiStyle& st = ImGui::GetStyle();
    ImGui::SetCursorPos(ImVec2(8 * s, 6 * s));
    StreamView* v = active_view();
    const twitch::ChannelInfo* ci = nullptr;
    if (v)
        if (auto it = info_.find(v->channel); it != info_.end()) ci = &it->second;

    ImGui::AlignTextToFramePadding();
    if (v) {
        std::string name = ci && !ci->display_name.empty() ? ci->display_name : shown_name(v->channel);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kAccent), "%s", name.c_str());
        if (ci && ci->live) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1, 0.3f, 0.3f, 1), "LIVE");
            ImGui::SameLine();
            ImGui::TextDisabled("%s viewers  |  %s", format_count(ci->viewers).c_str(), ci->game.c_str());
        }
    } else {
        ImGui::TextDisabled("No stream open");
    }

    // Right-aligned controls
    bool fav = v && is_favorite(v->channel);
    const char* fav_label = fav ? "Unfavorite" : "Favorite";
    const char* list_label = cfg_.show_sidebar ? "Hide list" : "Show list";
    const char* chat_label = cfg_.show_chat ? "Hide chat" : "Show chat";
    const char* add_label = "+ Add stream";
    const char* audio_label = "Audio";
    bool show_audio = views_.size() > 1;
    float combo_w = 170 * s;
    float sp = st.ItemSpacing.x;
    float right_w = (v ? button_w(fav_label) + sp : 0) + (show_audio ? button_w(audio_label) + sp : 0) + combo_w +
                    sp + button_w(add_label) + sp + button_w(list_label) + sp + button_w(chat_label);
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - right_w - 8 * s));
    if (v) {
        if (ImGui::Button(fav_label)) fav ? remove_favorite(v->channel) : add_favorite(v->channel);
        ImGui::SameLine();
    }
    if (show_audio) {
        if (ImGui::Button(audio_label)) ImGui::OpenPopup("##mixer");
        ImGui::SetItemTooltip("Volume of each stream, and which ones you hear");
        ImGui::SameLine();
        draw_mixer();
    }
    ImGui::SetNextItemWidth(combo_w);
    ImGui::Combo("##layout", &cfg_.layout, kLayoutNames, LayoutCount);
    ImGui::SetItemTooltip("Multi-stream layout");
    ImGui::SameLine();
    ImGui::BeginDisabled((int)views_.size() >= kMaxViews);
    if (ImGui::Button(add_label)) ImGui::OpenPopup("##addview");
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(list_label)) cfg_.show_sidebar = !cfg_.show_sidebar;
    ImGui::SameLine();
    if (ImGui::Button(chat_label)) cfg_.show_chat = !cfg_.show_chat;

    if (ImGui::BeginPopup("##addview")) {
        ImGui::TextDisabled("Watch another stream alongside");
        ImGui::SetNextItemWidth(240 * s);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::InputTextWithHint("##addch", "Channel name or URL", add_view_buf_, sizeof add_view_buf_,
                                     ImGuiInputTextFlags_EnterReturnsTrue)) {
            watch_new(add_view_buf_);
            add_view_buf_[0] = 0;
            ImGui::CloseCurrentPopup();
        }
        bool header = false;
        auto offer = [&](const std::string& login) {
            if (view_for_channel(login)) return;
            auto it = info_.find(login);
            if (it == info_.end() || !it->second.live) return;
            if (!header) {
                ImGui::SeparatorText("Live now");
                header = true;
            }
            std::string label = (it->second.display_name.empty() ? login : it->second.display_name) + "  (" +
                                format_count(it->second.viewers) + ")";
            if (ImGui::Selectable(label.c_str())) {
                watch_new(login);
                ImGui::CloseCurrentPopup();
            }
        };
        for (auto& f : cfg_.favorites) offer(f);
        for (auto& f : followed_live_)
            if (!is_favorite(f.login)) offer(f.login);
        ImGui::EndPopup();
    }

    if (ci && !ci->title.empty()) {
        ImGui::SetCursorPosX(8 * s);
        ImVec2 p = ImGui::GetCursorScreenPos();
        float w = ImGui::GetWindowWidth() - 16 * s;
        ImGui::Dummy(ImVec2(w, ImGui::GetTextLineHeight()));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(p, p + ImVec2(w, ImGui::GetTextLineHeight()), true);
        dl->AddText(p, IM_COL32(200, 200, 205, 255), ci->title.c_str());
        dl->PopClipRect();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", ci->title.c_str());
    }
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2 * s);
    ImGui::SetCursorPosX(0);
}

// ---------------------------------------------------------------- layouts

std::vector<ImVec4> App::compute_layout(ImVec2 pos, ImVec2 size) {
    int n = (int)views_.size();
    std::vector<ImVec4> r(n, ImVec4(0, 0, 0, 0));
    splitters_.clear();
    if (n == 0) return r;
    const float gap = 2.0f;
    const float hw = 4.0f * cfg_.ui_scale;  // half the width of a divider's grab area
    auto rect = [](float x, float y, float w, float h) { return ImVec4(x, y, std::max(0.f, w), std::max(0.f, h)); };
    int layout = n == 1 && cfg_.layout != Free ? Single : cfg_.layout;

    switch (layout) {
    case Single: {
        int shown = 0;
        for (int i = 0; i < n; i++)
            if (views_[i]->id == active_id_) shown = i;
        r[shown] = rect(pos.x, pos.y, size.x, size.y);
        break;
    }
    case Grid: {
        // Pick the column count that gives each 16:9 video the most area.
        int best_cols = 1;
        float best_area = -1;
        for (int cols = 1; cols <= n; cols++) {
            int rows = (n + cols - 1) / cols;
            float cw = (size.x - gap * (cols - 1)) / cols, ch = (size.y - gap * (rows - 1)) / rows;
            float vw = std::min(cw, ch * 16 / 9), vh = std::min(ch, cw * 9 / 16);
            if (vw * vh > best_area) {
                best_area = vw * vh;
                best_cols = cols;
            }
        }
        int cols = best_cols, rows = (n + cols - 1) / cols;
        fit_weights(cfg_.grid_cols, cols);
        fit_weights(cfg_.grid_rows, rows);
        auto cx = segments(cfg_.grid_cols, size.x, gap), cy = segments(cfg_.grid_rows, size.y, gap);
        for (int i = 0; i < n; i++) {
            int row = i / cols, col = i % cols;
            int in_row = std::min(cols, n - row * cols);
            float row_w = 0;  // center a short last row
            for (int c = 0; c < in_row; c++) row_w += cx[c].second + (c ? gap : 0);
            float offset = in_row < cols ? (size.x - row_w) * 0.5f - cx[0].first : 0;
            r[i] = rect(pos.x + offset + cx[col].first, pos.y + cy[row].first, cx[col].second, cy[row].second);
        }
        int full_rows = n / cols;  // column dividers only run along complete rows
        float full_h = full_rows > 0 ? cy[full_rows - 1].first + cy[full_rows - 1].second : 0;
        for (int c = 0; c + 1 < cols && full_rows > 0; c++) {
            float x = pos.x + cx[c].first + cx[c].second + gap * 0.5f;
            splitters_.push_back({ImVec2(x - hw, pos.y), ImVec2(x + hw, pos.y + full_h), true, &cfg_.grid_cols, c,
                                  nullptr, size.x - gap * (cols - 1)});
        }
        for (int rw = 0; rw + 1 < rows; rw++) {
            float y = pos.y + cy[rw].first + cy[rw].second + gap * 0.5f;
            splitters_.push_back({ImVec2(pos.x, y - hw), ImVec2(pos.x + size.x, y + hw), false, &cfg_.grid_rows, rw,
                                  nullptr, size.y - gap * (rows - 1)});
        }
        break;
    }
    case MainSide: {
        cfg_.side_split = std::clamp(cfg_.side_split, 0.3f, 0.92f);
        float main_w = (size.x - gap) * cfg_.side_split, side_w = size.x - gap - main_w;
        fit_weights(cfg_.side_tiles, n - 1);
        auto ty = segments(cfg_.side_tiles, size.y, gap);
        r[0] = rect(pos.x, pos.y, main_w, size.y);
        float sx = pos.x + main_w + gap;
        for (int i = 1; i < n; i++) r[i] = rect(sx, pos.y + ty[i - 1].first, side_w, ty[i - 1].second);
        float x = pos.x + main_w + gap * 0.5f;
        splitters_.push_back(
            {ImVec2(x - hw, pos.y), ImVec2(x + hw, pos.y + size.y), true, nullptr, 0, &cfg_.side_split, size.x - gap});
        for (int i = 0; i + 2 < n; i++) {
            float y = pos.y + ty[i].first + ty[i].second + gap * 0.5f;
            splitters_.push_back({ImVec2(sx, y - hw), ImVec2(pos.x + size.x, y + hw), false, &cfg_.side_tiles, i,
                                  nullptr, size.y - gap * (n - 2)});
        }
        break;
    }
    case MainBottom: {
        cfg_.bottom_split = std::clamp(cfg_.bottom_split, 0.3f, 0.92f);
        float main_h = (size.y - gap) * cfg_.bottom_split, bottom_h = size.y - gap - main_h;
        fit_weights(cfg_.bottom_tiles, n - 1);
        auto tx = segments(cfg_.bottom_tiles, size.x, gap);
        r[0] = rect(pos.x, pos.y, size.x, main_h);
        float by = pos.y + main_h + gap;
        for (int i = 1; i < n; i++) r[i] = rect(pos.x + tx[i - 1].first, by, tx[i - 1].second, bottom_h);
        float y = pos.y + main_h + gap * 0.5f;
        splitters_.push_back({ImVec2(pos.x, y - hw), ImVec2(pos.x + size.x, y + hw), false, nullptr, 0,
                              &cfg_.bottom_split, size.y - gap});
        for (int i = 0; i + 2 < n; i++) {
            float x = pos.x + tx[i].first + tx[i].second + gap * 0.5f;
            splitters_.push_back({ImVec2(x - hw, by), ImVec2(x + hw, pos.y + size.y), true, &cfg_.bottom_tiles, i,
                                  nullptr, size.x - gap * (n - 2)});
        }
        break;
    }
    case Free:
    default:
        for (int i = 0; i < n; i++) {
            ImVec4& f = views_[i]->free_rect;
            f.z = std::clamp(f.z, 0.1f, 1.0f);
            f.w = std::clamp(f.w, 0.1f, 1.0f);
            f.x = std::clamp(f.x, 0.0f, 1.0f - f.z);
            f.y = std::clamp(f.y, 0.0f, 1.0f - f.w);
            r[i] = rect(pos.x + f.x * size.x, pos.y + f.y * size.y, f.z * size.x, f.w * size.y);
        }
        break;
    }
    return r;
}

void App::draw_video_area() {
    if (!fullscreen_) draw_toolbar();
    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImVec2 size = ImGui::GetContentRegionAvail();
    if (size.x < 10 || size.y < 10) return;
    area_pos_ = pos;
    area_size_ = size;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos, pos + size, IM_COL32(0, 0, 0, 255));

    if (views_.empty()) {
        const char* msg = "Pick a channel from the sidebar  (Ctrl+click to add more streams)";
        ImVec2 ts = ImGui::CalcTextSize(msg);
        dl->AddText(pos + (size - ts) * 0.5f, IM_COL32(200, 200, 200, 255), msg);
        ImGui::Dummy(size);
        return;
    }

    auto rects = compute_layout(pos, size);
    bool free_mode = cfg_.layout == Free && !views_.empty();
    // Draw order: in the Free layout the focused view goes on top.
    std::vector<int> order(views_.size());
    std::iota(order.begin(), order.end(), 0);
    if (free_mode)
        std::stable_partition(order.begin(), order.end(), [&](int i) { return views_[i]->id != active_id_; });

    // The topmost view under the mouse gets the hover (views can overlap in the Free layout).
    hover_view_id_ = -1;
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
        for (int i : order) {
            ImVec4 r = rects[i];
            if (r.z > 0 && ImGui::IsMouseHoveringRect(ImVec2(r.x, r.y), ImVec2(r.x + r.z, r.y + r.w)))
                hover_view_id_ = views_[i]->id;
        }

    // Dividers take the mouse before the tiles under them.
    for (auto& sp : splitters_)
        if (ImGui::IsMouseHoveringRect(sp.min, sp.max)) hover_view_id_ = -1;
    if (splitter_active_) hover_view_id_ = -1;

    for (int i : order) {
        ImVec4 r = rects[i];
        if (r.z <= 1 || r.w <= 1) continue;
        draw_view(*views_[i], ImVec2(r.x, r.y), ImVec2(r.z, r.w), free_mode);
    }
    draw_splitters();
    ImGui::SetCursorScreenPos(pos);
    ImGui::Dummy(size);
}

// ---------------------------------------------------------------- a single view

void App::draw_view(StreamView& v, ImVec2 p, ImVec2 sz, bool free_mode) {
    ImGuiIO& io = ImGui::GetIO();
    float s = cfg_.ui_scale;
    double now = now_seconds();
    bool multi = views_.size() > 1;
    bool active = v.id == active_id_;
    Player& pl = *v.player;
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImGui::PushID(v.id);
    ImGui::PushClipRect(p, p + sz, true);
    dl->AddRectFilled(p, p + sz, IM_COL32(0, 0, 0, 255));
    if (pl.active()) {
        ImVec2 fbs = io.DisplayFramebufferScale;
        pl.ensure_target(int(sz.x * fbs.x), int(sz.y * fbs.y));
        dl->AddImage(pl.texture(), p, p + sz);
    }

    // Status in the middle
    std::string status;
    if (!v.player_error.empty())
        status = "Video unavailable: " + v.player_error;
    else if (v.resolving)
        status = "Loading " + shown_name(v.channel) + "...";
    else if (!v.status.empty())
        status = v.status;
    else if (pl.active() && (!pl.has_frame() || pl.buffering()))
        status = "Buffering...";
    if (!status.empty()) {
        ImVec2 ts = ImGui::CalcTextSize(status.c_str());
        ImVec2 tp = p + ImVec2((sz.x - ts.x) * 0.5f, (sz.y - ts.y) * 0.5f);
        dl->AddRectFilled(tp - ImVec2(10, 6), tp + ts + ImVec2(10, 6), IM_COL32(0, 0, 0, 160), 6);
        dl->AddText(tp, IM_COL32(230, 230, 230, 255), status.c_str());
    }

    // Interaction surface. Controls are drawn over it and win the hover, so visibility uses the
    // per-view hover computed in draw_video_area().
    // Overlapping views (Free layout): only the topmost one under the mouse, or one already being dragged, takes input.
    ImGuiID active_item = GImGui->ActiveId;
    bool owns_mouse = active_item == ImGui::GetID("##view") || active_item == ImGui::GetID("##grip");
    bool blocked = free_mode && hover_view_id_ != v.id && !owns_mouse;
    ImGui::SetCursorScreenPos(p);
    ImGui::SetNextItemAllowOverlap();
    if (blocked) ImGui::PushItemFlag(ImGuiItemFlags_Disabled, true);
    ImGui::InvisibleButton("##view", sz);
    if (blocked) ImGui::PopItemFlag();
    bool area_hovered = ImGui::IsItemHovered() && hover_view_id_ == v.id;
    bool in_rect = hover_view_id_ == v.id;

    if (free_mode) {
        // Drag anywhere on the video to move it.
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
            v.free_rect.x += io.MouseDelta.x / area_size_.x;
            v.free_rect.y += io.MouseDelta.y / area_size_.y;
        }
    } else if (multi) {
        // Drag a view onto another one to swap their places.
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload("TV_VIEW", &v.id, sizeof v.id);
            ImGui::Text("Move %s", shown_name(v.channel).c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* pay = ImGui::AcceptDragDropPayload("TV_VIEW")) {
                int other = *static_cast<const int*>(pay->Data);
                if (other != v.id) {
                    pending_swap_a_ = other;
                    pending_swap_b_ = v.id;
                }
            }
            ImGui::EndDragDropTarget();
        }
    }
    if (ImGui::BeginPopupContextItem("##viewctx")) {
        if (!views_.empty() && views_[0].get() != &v && ImGui::MenuItem("Move to main tile")) {
            pending_swap_a_ = v.id;
            pending_swap_b_ = views_[0]->id;
        }
        if (ImGui::MenuItem(v.muted ? "Unmute" : "Mute")) {
            v.muted = !v.muted;
            apply_audio(v);
        }
        ImGui::SetNextItemWidth(160 * s);
        if (ImGui::SliderInt("##ctxvol", &v.volume, 0, 100, "Volume %d%%")) {
            if (active) cfg_.volume = v.volume;
            apply_audio(v);
        }
        if (multi && !cfg_.audio_follows_focus && ImGui::MenuItem("Only hear this stream")) {
            for (auto& o : views_) {
                o->muted = o.get() != &v;
                apply_audio(*o);
            }
        }
        if (ImGui::MenuItem("Reload")) resolve_stream(v);
        if (!is_debug_channel(v.channel)) {
            bool fav = is_favorite(v.channel);
            if (ImGui::MenuItem(fav ? "Remove from favorites" : "Add to favorites"))
                fav ? remove_favorite(v.channel) : add_favorite(v.channel);
            if (ImGui::MenuItem("Open on twitch.tv")) open_url("https://www.twitch.tv/" + v.channel);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Close")) pending_close_ = v.id;
        ImGui::EndPopup();
    }

    if (in_rect && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
        if (!active)
            set_active(v.id);
        else
            chat_view_id_ = v.id;  // its chat, if another chat tab was picked
    }
    if (area_hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) toggle_fullscreen();
    if (in_rect && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0)) v.last_mouse_move = now;
    if (area_hovered && io.MouseWheel != 0) {
        v.volume = std::clamp(v.volume + int(io.MouseWheel * 5), 0, 100);
        if (active) cfg_.volume = v.volume;
        apply_audio(v);
        v.last_mouse_move = now;
    }

    // Resize grip (Free layout)
    if (free_mode) {
        float g = 18 * s;
        ImVec2 gp = p + sz - ImVec2(g, g);
        ImGui::SetCursorScreenPos(gp);
        ImGui::SetNextItemAllowOverlap();
        if (blocked) ImGui::PushItemFlag(ImGuiItemFlags_Disabled, true);
        ImGui::InvisibleButton("##grip", ImVec2(g, g));
        if (blocked) ImGui::PopItemFlag();
        bool grip_hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
            v.free_rect.z += io.MouseDelta.x / area_size_.x;
            v.free_rect.w += io.MouseDelta.y / area_size_.y;
        }
        if (grip_hot) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
        if (in_rect || grip_hot)
            dl->AddTriangleFilled(p + sz - ImVec2(g, 2), p + sz - ImVec2(2, 2), p + sz - ImVec2(2, g),
                                  grip_hot ? kAccent : IM_COL32(255, 255, 255, 120));
    }

    // Label, focus border, ad badge
    float y = p.y + 6 * s;
    if (multi) {
        bool eff_muted = v.muted || (cfg_.audio_follows_focus && !active);
        std::string label = shown_name(v.channel) + (eff_muted                     ? "  (muted)"
                                         : !cfg_.audio_follows_focus ? "  " + std::to_string(v.volume) + "%"
                                                                     : "");
        ImVec2 ls = ImGui::CalcTextSize(label.c_str());
        ImVec2 lp(p.x + 6 * s, y);
        dl->AddRectFilled(lp - ImVec2(4, 2), lp + ls + ImVec2(4, 2), active ? IM_COL32(145, 70, 255, 210) : IM_COL32(0, 0, 0, 150), 4);
        dl->AddText(lp, IM_COL32_WHITE, label.c_str());
        y += ls.y + 8 * s;
        if (active) dl->AddRect(p + ImVec2(1, 1), p + sz - ImVec2(1, 1), kAccent, 0.0f, 2.0f);
    }
    if (cfg_.block_ads && cfg_.show_ad_badge && proxy_ok_ && pl.active()) {
        auto ps = proxy_.status(v.id);
        std::string badge_s;
        if (ps.in_ad) {
            // Countdown from the length Twitch announced; if the break runs past it (or none was given),
            // show how long it has lasted instead.
            auto mmss = [](double secs) {
                int t = std::max(0, int(secs + 0.5));
                char buf[16];
                snprintf(buf, sizeof buf, "%d:%02d", t / 60, t % 60);
                return std::string(buf);
            };
            double elapsed = now_seconds() - ps.ad_started, left = ps.ad_secs - elapsed;
            std::string when = left >= 1 ? mmss(left) + " left" : mmss(elapsed) + " so far";
            badge_s = ps.on_backup ? "Ad blocked (" + when + ") - playing " +
                                         (ps.backup_name.empty() ? std::string("a backup") : ps.backup_name) +
                                         " backup until it ends"
                                   : "Ad break (" + when + ") - no ad-free backup, the stream resumes after it";
        }
        const char* badge = badge_s.empty() ? nullptr : badge_s.c_str();
        if (badge) {
            ImVec2 bp(p.x + 6 * s, y);
            ImVec2 bs = ImGui::CalcTextSize(badge);
            dl->AddRectFilled(bp - ImVec2(4, 2), bp + bs + ImVec2(4, 2), IM_COL32(145, 70, 255, 200), 4);
            dl->AddText(bp, IM_COL32_WHITE, badge);
        }
    }

    // Controls bar
    float bar_h = ImGui::GetFrameHeight() + 12 * s;
    ImVec2 bar_a(p.x, p.y + sz.y - bar_h);
    bool over_bar = in_rect && io.MousePos.y >= bar_a.y;
    bool popup = active && ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    bool recent = now - v.last_mouse_move < cfg_.controls_hide_sec;
    bool show_controls = (in_rect && (recent || over_bar)) || v.controls_active || popup ||
                         (debug_controls_ && active) || (!pl.active() && !v.resolving && !v.channel.empty());
    if (area_hovered && !recent && fullscreen_) ImGui::SetMouseCursor(ImGuiMouseCursor_None);
    v.controls_active = false;

    if (show_controls && sz.x > 120 * s && sz.y > bar_h * 2) {
        dl->AddRectFilledMultiColor(bar_a - ImVec2(0, bar_h), p + sz, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0),
                                    IM_COL32(0, 0, 0, 200), IM_COL32(0, 0, 0, 200));
        ImGui::SetCursorScreenPos(bar_a + ImVec2(8 * s, 6 * s));
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(40, 40, 48, 220));
        float sp = ImGui::GetStyle().ItemSpacing.x;
        float right_edge = p.x + sz.x - 8 * s - (free_mode ? 18 * s : 0);

        // Right group first in width terms, so the left group can shrink to fit.
        const char* fs_label = fullscreen_ ? "Exit fullscreen" : "Fullscreen";
        const char* close_label = "Close";
        float right_w = button_w(fs_label) + (multi ? sp + button_w(close_label) : 0);
        bool show_right = sz.x > 520 * s;

        if (ImGui::Button(pl.paused() ? "Play" : "Pause")) pl.set_paused(!pl.paused());
        ImGui::SameLine();
        if (ImGui::Button("Reload")) resolve_stream(v);
        ImGui::SetItemTooltip("Reload the stream (jumps back to live)");
        ImGui::SameLine();
        if (ImGui::Button(v.muted ? "Unmute" : "Mute")) {
            v.muted = !v.muted;
            if (active) cfg_.muted = v.muted;
            apply_audio(v);
        }
        float room = (show_right ? right_edge - right_w - sp : right_edge) - ImGui::GetCursorScreenPos().x - sp;
        float vol_w = 100 * s, q_w = 150 * s;
        if (room > vol_w + sp) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(vol_w);
            if (ImGui::SliderInt("##vol", &v.volume, 0, 100, "Vol %d%%")) {
                if (active) cfg_.volume = v.volume;
                apply_audio(v);
            }
            v.controls_active |= ImGui::IsItemActive();
            room -= vol_w + sp;
        }
        if (room > q_w + sp) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(q_w);
            const char* preview = v.variant_idx >= 0 ? v.variants[v.variant_idx].name.c_str() : "Quality";
            if (ImGui::BeginCombo("##quality", preview)) {
                v.controls_active = true;
                for (int i = 0; i < (int)v.variants.size(); i++)
                    if (ImGui::Selectable(v.variants[i].name.c_str(), i == v.variant_idx)) play_variant(v, i);
                ImGui::EndCombo();
            }
        }
        if (show_right) {
            ImGui::SameLine(0, 0);
            ImGui::SetCursorScreenPos(ImVec2(right_edge - right_w, bar_a.y + 6 * s));
            if (ImGui::Button(fs_label)) toggle_fullscreen();
            if (multi) {
                ImGui::SameLine();
                if (ImGui::Button(close_label)) pending_close_ = v.id;
            }
        } else if (multi) {
            // Narrow tile: just a close button in the corner.
            ImGui::SetCursorScreenPos(ImVec2(p.x + sz.x - button_w("X") - 6 * s, p.y + 6 * s));
            if (ImGui::Button("X")) pending_close_ = v.id;
        }
        ImGui::PopStyleColor();
    }

    if (v.offline && sz.y > 120 * s) {
        ImGui::SetCursorScreenPos(ImVec2(p.x + (sz.x - 80 * s) * 0.5f, p.y + sz.y * 0.5f + 22 * s));
        if (ImGui::Button("Retry", ImVec2(80 * s, 0))) resolve_stream(v);
    }

    ImGui::PopClipRect();
    ImGui::PopID();
}

// ---------------------------------------------------------------- dividers & audio mixer

void App::draw_splitters() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    splitter_active_ = false;
    ImGui::PushID("##splitters");
    for (size_t k = 0; k < splitters_.size(); k++) {
        Splitter& sp = splitters_[k];
        ImVec2 sz = sp.max - sp.min;
        if (sz.x < 1 || sz.y < 1) continue;
        ImGui::PushID(int(k));
        ImGui::SetCursorScreenPos(sp.min);
        ImGui::InvisibleButton("##split", sz);
        bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
        if (hov || act) ImGui::SetMouseCursor(sp.vertical ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
        if (ImGui::IsItemActivated()) {
            split_start_a_ = sp.w ? (*sp.w)[sp.i] : *sp.frac;
            split_start_b_ = sp.w ? (*sp.w)[sp.i + 1] : 0;
        }
        if (act) {
            // Measured from where the drag started, so the divider stays under the mouse.
            splitter_active_ = true;
            ImVec2 dd = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
            float d = (sp.vertical ? dd.x : dd.y) / std::max(1.0f, sp.len);
            if (sp.w) {
                auto& w = *sp.w;
                float pair = split_start_a_ + split_start_b_;
                if (pair > 2 * kMinShare) {
                    w[sp.i] = std::clamp(split_start_a_ + d, kMinShare, pair - kMinShare);
                    w[sp.i + 1] = pair - w[sp.i];
                }
            } else {
                *sp.frac = std::clamp(split_start_a_ + d, 0.3f, 0.92f);
            }
        }
        if (hov && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {  // back to equal sizes
            if (sp.w)
                std::fill(sp.w->begin(), sp.w->end(), 1.0f / float(sp.w->size()));
            else
                *sp.frac = 0.75f;
        }
        if (hov || act) {
            ImVec2 c = (sp.min + sp.max) * 0.5f;
            float t = 2.0f * cfg_.ui_scale;
            ImVec2 a = sp.vertical ? ImVec2(c.x - t * 0.5f, sp.min.y) : ImVec2(sp.min.x, c.y - t * 0.5f);
            ImVec2 b = sp.vertical ? ImVec2(c.x + t * 0.5f, sp.max.y) : ImVec2(sp.max.x, c.y + t * 0.5f);
            dl->AddRectFilled(a, b, act ? kAccent : IM_COL32(145, 70, 255, 160));
        }
        if (hov && !act) ImGui::SetTooltip("Drag to resize, double-click to reset");
        ImGui::PopID();
    }
    ImGui::PopID();
}

void App::reset_tile_sizes() {
    cfg_.grid_cols.clear();
    cfg_.grid_rows.clear();
    cfg_.side_tiles.clear();
    cfg_.bottom_tiles.clear();
    cfg_.side_split = cfg_.bottom_split = 0.75f;
}

void App::draw_mixer() {
    if (!ImGui::BeginPopup("##mixer")) return;
    float s = cfg_.ui_scale;
    ImGui::SeparatorText("What you hear");
    bool all = !cfg_.audio_follows_focus;
    bool changed = false;
    if (ImGui::RadioButton("Only the focused stream", !all)) changed = all;
    if (ImGui::RadioButton("All streams at once", all)) changed = !all;
    if (changed) {
        cfg_.audio_follows_focus = !cfg_.audio_follows_focus;
        for (auto& v : views_) apply_audio(*v);
    }

    ImGui::SeparatorText("Streams");
    if (ImGui::BeginTable("##mix", 4, ImGuiTableFlags_SizingFixedFit)) {
        for (auto& vp : views_) {
            StreamView& v = *vp;
            bool active = v.id == active_id_;
            bool audible = !v.muted && (!cfg_.audio_follows_focus || active);
            ImGui::PushID(v.id);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImVec4 col = audible ? ImGui::ColorConvertU32ToFloat4(kAccent) : ImGui::GetStyle().Colors[ImGuiCol_TextDisabled];
            ImGui::TextColored(col, "%s", shown_name(v.channel).c_str());
            if (!audible)
                ImGui::SetItemTooltip("%s", v.muted ? "Muted" : "Not focused (only the focused stream plays sound)");
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(160 * s);
            if (ImGui::SliderInt("##v", &v.volume, 0, 100, "%d%%")) {
                if (active) cfg_.volume = v.volume;
                apply_audio(v);
            }
            ImGui::TableNextColumn();
            if (ImGui::Button(v.muted ? "Unmute" : "Mute")) {
                v.muted = !v.muted;
                if (active) cfg_.muted = v.muted;
                apply_audio(v);
            }
            ImGui::TableNextColumn();
            if (cfg_.audio_follows_focus) {
                ImGui::BeginDisabled(active && !v.muted);
                if (ImGui::Button("Listen")) {
                    v.muted = false;
                    set_active(v.id);
                }
                ImGui::EndDisabled();
                ImGui::SetItemTooltip("Focus this stream to hear it");
            } else {
                if (ImGui::Button("Solo"))
                    for (auto& o : views_) {
                        o->muted = o.get() != &v;
                        apply_audio(*o);
                    }
                ImGui::SetItemTooltip("Mute every other stream");
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::TextDisabled("Tip: scroll over a stream to change its volume.");
    ImGui::EndPopup();
}
