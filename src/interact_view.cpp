// Polls, predictions, Channel Points and Bits.
// Twitch has no API for viewers to vote, bet, redeem or cheer from other apps, so the app shows what is
// going on and hands the action itself to the channel's chat popout on twitch.tv.
#include "app.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>

#include "emoji.hpp"
#include "util.hpp"

using twitch::Vote;

namespace {

constexpr double kResultsSec = 60;  // how long a finished poll or prediction stays up

std::string short_number(long long n) {
    char b[32];
    if (n >= 1000000000)
        snprintf(b, sizeof b, "%.1fB", n / 1e9);
    else if (n >= 1000000)
        snprintf(b, sizeof b, "%.1fM", n / 1e6);
    else if (n >= 10000)
        snprintf(b, sizeof b, "%.1fK", n / 1e3);
    else
        snprintf(b, sizeof b, "%lld", n);
    return b;
}

std::string clock_text(double seconds) {
    int s = std::max(0, (int)std::ceil(seconds));
    char b[24];
    if (s >= 3600)
        snprintf(b, sizeof b, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else
        snprintf(b, sizeof b, "%d:%02d", s / 60, s % 60);
    return b;
}

ImU32 cheer_color(long long bits) {
    return bits >= 100000 ? IM_COL32(243, 167, 26, 255) : bits >= 10000 ? IM_COL32(244, 48, 33, 255)
         : bits >= 5000   ? IM_COL32(0, 153, 254, 255)  : bits >= 1000  ? IM_COL32(29, 178, 165, 255)
         : bits >= 100    ? IM_COL32(177, 92, 240, 255) : IM_COL32(151, 151, 151, 255);
}

bool finished(const Vote& v) { return v.state == Vote::Ended || v.state == Vote::Canceled; }

}  // namespace

// ================================================================ data

void App::open_twitch_chat(const std::string& channel) {
    if (!channel.empty() && !is_debug_channel(channel))
        open_url("https://www.twitch.tv/popout/" + channel + "/chat");
}

void App::apply_vote(ChatRoom& r, const Vote& v) {
    double now = now_seconds();
    auto it = std::find_if(r.votes.begin(), r.votes.end(), [&](auto& c) { return c.vote.id == v.id; });
    if (v.state == Vote::Hidden) {
        if (it != r.votes.end()) r.votes.erase(it);
        return;
    }
    if (it == r.votes.end()) {
        if (finished(v)) return;  // over before we saw it
        VoteCard c;
        c.vote = v;
        c.updated = now;
        c.collapsed = v.state == Vote::Locked;  // already waiting for the result when we joined
        r.votes.push_back(std::move(c));
        return;
    }
    // Messages and polled answers can arrive out of order: states and totals only go forward.
    if (v.state < it->vote.state || (v.state == it->vote.state && v.total() < it->vote.total())) return;
    if (finished(v) && !finished(it->vote)) {
        it->ended = now;
        it->collapsed = false;
    }
    it->vote = v;
    it->updated = now;
}

void App::load_interactions(ChatRoom& r) {
    r.interact_inflight = true;
    std::string channel = r.channel, id = r.channel_id;
    double asked = now_seconds();
    pool_.submit([this, channel, id, asked] {
        auto data = std::make_shared<twitch::Interactions>();
        std::string err;
        bool ok = twitch::fetch_interactions(id, *data, err);
        if (!ok) fprintf(stderr, "channel points: %s\n", err.c_str());
        mq_.post([this, channel, id, asked, ok, data] {
            ChatRoom* r = room_for(channel);
            if (!r || r->channel_id != id) return;
            r->interact_inflight = false;
            r->interact_at = now_seconds();
            r->interact_failed = !ok;
            if (!ok) return;
            if (cfg_.show_votes) {
                for (auto& v : data->predictions) apply_vote(*r, v);
                // Predictions that ended while we weren't connected are missing from the answer.
                std::erase_if(r->votes, [&](const VoteCard& c) {
                    return c.vote.kind == Vote::Prediction && !finished(c.vote) && c.updated < asked &&
                           std::none_of(data->predictions.begin(), data->predictions.end(),
                                        [&](auto& v) { return v.id == c.vote.id; });
                });
            }
            bool first = !r->interact_loaded;
            r->interact_loaded = true;
            r->interact = std::move(*data);
            if (!first) return;
            // Messages that arrived before this: name their rewards, draw their cheermotes.
            for (auto& m : r->messages) {
                resolve_reward(*r, m);
                if (m.bits > 0) build_segments(*r, m);
            }
        });
    });
}

// Every frame: follow the open channels, refresh what's due and drop finished cards.
void App::update_interactions() {
    double now = now_seconds();
    std::vector<std::string> ids;
    for (auto& [ch, r] : rooms_) {
        std::erase_if(r->votes, [&](VoteCard& c) {
            // The end of a poll can be missed (lost connection): don't leave it open forever.
            if (c.vote.kind == Vote::Poll && c.vote.state == Vote::Active && now > c.vote.ends_at + 15) {
                c.vote.state = Vote::Ended;
                c.ended = now;
            }
            return finished(c.vote) && now > c.ended + kResultsSec;
        });
        if (is_debug_channel(ch) || r->channel_id.empty()) continue;
        ids.push_back(r->channel_id);
        // Predictions are pushed; without that connection, ask for them instead.
        double every = r->interact_failed ? 60 : cfg_.show_votes && !events_.connected() ? 30 : 600;
        if (!r->interact_inflight && now >= r->interact_at + every) load_interactions(*r);
    }
    if (!cfg_.show_votes) ids.clear();
    std::sort(ids.begin(), ids.end());
    if (ids != event_ids_) {
        event_ids_ = ids;
        events_.set_channels(ids);
    }
}

void App::debug_events(const std::string& path) {
    ChatRoom* r = active_room();
    std::ifstream f(fs_path(path));
    std::string line;
    while (r && std::getline(f, line)) {
        Vote v;
        if (parse_vote_event(line, v)) apply_vote(*r, v);
    }
}

// ================================================================ chat messages

void App::resolve_reward(const ChatRoom& r, ChatMessage& m) {
    if (m.reward_id.empty()) return;
    std::string text;
    if (m.reward_id == "highlighted-message") {
        text = "Highlighted message";
    } else {
        text = "Redeemed a Channel Points reward";
        for (auto& w : r.interact.rewards)
            if (w.id == m.reward_id) text = "Redeemed " + w.title + " (" + short_number(w.cost) + ")";
    }
    if (text == m.reward_text) return;
    m.reward_text = text;
    m.lk_width = -1;
}

// "Cheer100" in a message with bits: the animated cheermote, then the amount in its color.
bool App::add_cheer(const ChatRoom& r, ChatMessage& m, const std::string& word) {
    if (m.bits <= 0) return false;
    size_t d = word.size();
    while (d > 0 && word[d - 1] >= '0' && word[d - 1] <= '9') d--;
    if (d == 0 || d == word.size() || word.size() - d > 9) return false;
    long long bits = std::atoll(word.c_str() + d);
    std::string prefix = to_lower(word.substr(0, d));
    auto& all = r.interact.cheermotes;
    auto c = std::find_if(all.begin(), all.end(), [&](auto& x) { return x.prefix == prefix; });
    if (c == all.end() || bits <= 0) return false;
    const twitch::Cheermote::Tier* tier = &c->tiers.front();
    for (auto& t : c->tiers)
        if (t.bits <= bits) tier = &t;
    auto& e = cheer_emotes_[tier->url];
    if (!e) {
        e = std::make_shared<Emote>();
        e->name = word.substr(0, d);
        e->provider = "Cheermote";
        e->url = tier->url;
        e->hint_w = e->hint_h = 28;
    }
    touch(e);
    Seg img;
    img.kind = Seg::EmoteK;
    img.text = word.substr(0, d);
    img.emote = e;
    m.segs.push_back(std::move(img));
    Seg amount;
    amount.space_before = false;
    amount.text = word.substr(d);
    amount.col = cheer_color(bits);
    m.segs.push_back(std::move(amount));
    return true;
}

// ================================================================ cards above the chat

float App::draw_emoji_text(ImVec2 pos, ImU32 col, const std::string& text, float wrap) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float line = ImGui::GetTextLineHeight(), space = ImGui::CalcTextSize(" ").x;
    float x = 0, y = 0;
    for (auto& word : split(text, ' ')) {
        if (word.empty()) continue;
        std::vector<TextPiece> pieces;
        if (cfg_.emoji_images)
            pieces = split_emoji(word);
        else
            pieces.push_back({word, false, {}});
        float w = 0;
        for (auto& p : pieces) w += p.emoji ? line : ImGui::CalcTextSize(p.text.c_str()).x;
        if (x > 0) x += space;
        if (wrap > 0 && x > 0 && x + w > wrap) {
            x = 0;
            y += line;
        }
        for (auto& p : pieces) {
            ImVec2 at(pos.x + x, pos.y + y);
            if (p.emoji) {
                EmotePtr e = emoji_emote(p.text, p.code);
                touch(e);
                if (e->img->ready()) dl->AddImage(e->img->frame(0), at, at + ImVec2(line, line));
                x += line;
            } else {
                dl->AddText(at, col, p.text.c_str());
                x += ImGui::CalcTextSize(p.text.c_str()).x;
            }
        }
    }
    return y + line;
}

void App::draw_vote_card(ChatRoom& r, VoteCard& c, bool& dismiss) {
    float s = cfg_.ui_scale;
    const Vote& v = c.vote;
    bool poll = v.kind == Vote::Poll;
    double left = v.ends_at - now_seconds();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 dim = IM_COL32(150, 150, 162, 255);

    // Header: kind and state on the left, collapse and close on the right.
    std::string state;
    if (v.state == Vote::Active)
        state = left > 0 ? clock_text(left) + " left" : "closing...";
    else if (v.state == Vote::Locked)
        state = "waiting for the result";
    else
        state = v.state == Vote::Canceled ? "canceled, points refunded" : poll ? "final results" : "result";
    if (ImGui::ArrowButton("##fold", c.collapsed ? ImGuiDir_Right : ImGuiDir_Down)) c.collapsed = !c.collapsed;
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImVec4(0.72f, 0.53f, 1.0f, 1), "%s", poll ? "Poll" : "Prediction");
    ImGui::SameLine();
    ImGui::TextDisabled("%s", state.c_str());
    float close_w = ImGui::GetFrameHeight();
    ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - close_w);
    if (ImGui::Button("x", ImVec2(close_w, 0))) dismiss = true;
    ImGui::SetItemTooltip("Hide");
    float title_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    float title_h = draw_emoji_text(ImGui::GetCursorScreenPos(), IM_COL32_WHITE, v.title, title_w);
    ImGui::Dummy(ImVec2(title_w, title_h));
    if (c.collapsed) return;

    long long total = v.total();
    float w = ImGui::GetContentRegionAvail().x;
    float row_h = ImGui::GetTextLineHeight() + 8 * s;
    for (size_t i = 0; i < v.options.size(); i++) {
        auto& o = v.options[i];
        float share = total > 0 ? float(double(o.amount) / double(total)) : 0;
        ImVec2 a = ImGui::GetCursorScreenPos(), b(a.x + w, a.y + row_h);
        ImGui::PushID((int)i);
        ImGui::InvisibleButton("##opt", ImVec2(std::max(1.0f, w), row_h));
        bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        bool pink = o.color == "PINK";
        ImU32 fill = pink ? IM_COL32(200, 30, 110, 150) : poll ? IM_COL32(120, 65, 210, 150) : IM_COL32(45, 95, 220, 150);
        dl->AddRectFilled(a, b, IM_COL32(48, 48, 56, 255), 4 * s);
        if (share > 0) dl->AddRectFilled(a, ImVec2(a.x + std::max(4 * s, w * share), b.y), fill, 4 * s);
        if (o.winner) dl->AddRect(a, b, IM_COL32(90, 220, 150, 255), 4 * s, 1.5f * s);

        char pct[16];
        snprintf(pct, sizeof pct, "%.0f%%", share * 100);
        std::string right = std::string(pct) + "  " + short_number(o.amount);
        ImVec2 rs = ImGui::CalcTextSize(right.c_str());
        float ty = a.y + 4 * s, rx = b.x - rs.x - 7 * s;
        dl->AddText(ImVec2(rx, ty), IM_COL32(225, 225, 232, 255), right.c_str());
        dl->PushClipRect(a, ImVec2(std::max(a.x, rx - 6 * s), b.y), true);
        draw_emoji_text(ImVec2(a.x + 7 * s, ty), IM_COL32_WHITE, (o.winner ? "Winner: " : "") + o.title, 0);
        dl->PopClipRect();
        if (hovered) {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(o.title.c_str());
            if (poll) {
                ImGui::TextDisabled("%lld votes from %lld people", o.amount, o.users);
            } else {
                ImGui::TextDisabled("%lld points from %lld people", o.amount, o.users);
                if (o.amount > 0) ImGui::TextDisabled("Pays 1:%.2f", double(total) / double(o.amount));
            }
            ImGui::EndTooltip();
        }
    }

    std::string note = short_number(total) + (poll ? " votes" : " points");
    if (poll && v.points_per_vote > 0) note += ", extra votes " + short_number(v.points_per_vote) + " points";
    if (poll && v.bits_per_vote > 0) note += ", " + short_number(v.bits_per_vote) + " Bits";
    if (v.state == Vote::Active) {
        if (ImGui::Button(poll ? "Vote on Twitch" : "Predict on Twitch")) open_twitch_chat(r.channel);
        ImGui::SetItemTooltip("Opens this channel's chat on twitch.tv in your browser, where you can %s.",
                              poll ? "vote" : "place your points");
        float nw = ImGui::CalcTextSize(note.c_str()).x;
        ImGui::SameLine();
        if (nw > ImGui::GetContentRegionAvail().x) ImGui::NewLine();
    }
    ImGui::PushStyleColor(ImGuiCol_Text, dim);
    ImGui::TextWrapped("%s", note.c_str());
    ImGui::PopStyleColor();
}

void App::draw_votes(ChatRoom& r) {
    if (!cfg_.show_votes) return;
    bool any = std::any_of(r.votes.begin(), r.votes.end(), [](auto& c) { return !c.dismissed; });
    if (!any) return;
    float s = cfg_.ui_scale;
    float max_h = std::max(80 * s, ImGui::GetContentRegionAvail().y * 0.45f);
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, max_h));
    ImGui::BeginChild("##votes", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY);
    for (auto& c : r.votes) {
        if (c.dismissed) continue;
        ImGui::PushID(c.vote.id.c_str());
        ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(32, 32, 38, 255));
        ImGui::BeginChild("##card", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders);
        ImGui::PopStyleColor();
        draw_vote_card(r, c, c.dismissed);
        ImGui::EndChild();
        ImGui::PopID();
    }
    ImGui::EndChild();
}

// ================================================================ rewards menu

float App::rewards_button_width() const {
    return ImGui::CalcTextSize("Rewards").x + ImGui::GetStyle().FramePadding.x * 2;
}

void App::draw_rewards_button(ChatRoom* r) {
    float s = cfg_.ui_scale;
    ImGui::BeginDisabled(!r);
    if (ImGui::Button("Rewards")) {
        ImGui::OpenPopup("##rewards");
        if (now_seconds() > r->interact_at + 30) r->interact_at = -1e9;  // prices and stock may have changed
    }
    ImGui::SetItemTooltip("Channel Points and Bits");
    ImGui::EndDisabled();
    ImVec2 bmax = ImGui::GetItemRectMax();
    float top = ImGui::GetItemRectMin().y;
    ImGui::SetNextWindowPos(ImVec2(bmax.x, top - 4 * s), ImGuiCond_Always, ImVec2(1, 1));
    ImGui::SetNextWindowSize(ImVec2(330 * s, 0));
    if (!r || !ImGui::BeginPopup("##rewards")) return;

    auto& in = r->interact;
    auto icon = [&](const std::string& url, float size) {
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(size, size));
        if (url.empty()) return;
        auto img = images_.get(url);
        if (img->ready()) ImGui::GetWindowDrawList()->AddImage(img->frame(0), p, p + ImVec2(size, size));
    };
    float line = ImGui::GetTextLineHeight();
    if (!in.points_icon.empty()) {
        icon(in.points_icon, line);
        ImGui::SameLine();
    }
    ImGui::TextUnformatted(in.points_name.empty() ? "Channel Points" : in.points_name.c_str());
    if (ImGui::Button("Open on Twitch")) {
        open_twitch_chat(r->channel);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SetItemTooltip("Your balance, bonus chests and rewards, in this channel's chat on twitch.tv");
    ImGui::SameLine();
    if (ImGui::Button("Cheer with Bits")) {
        open_twitch_chat(r->channel);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SetItemTooltip("Bits are spent on twitch.tv, never by this app: use the Bits button in the chat that opens.");
    ImGui::Separator();

    if (!r->interact_loaded) {
        ImGui::TextDisabled("%s", r->interact_failed ? "Couldn't load the rewards." : "Loading...");
    } else if (!in.points_enabled) {
        ImGui::TextDisabled("This channel doesn't use Channel Points.");
    } else if (in.rewards.empty()) {
        ImGui::TextDisabled("No rewards right now.");
    } else {
        float row_h = 28 * s;
        float list_h = std::min(320 * s, (float)in.rewards.size() * (row_h + ImGui::GetStyle().ItemSpacing.y));
        ImGui::BeginChild("##list", ImVec2(0, list_h));
        for (size_t i = 0; i < in.rewards.size(); i++) {
            auto& w = in.rewards[i];
            ImGui::PushID((int)i);
            ImVec2 p = ImGui::GetCursorScreenPos();
            float width = ImGui::GetContentRegionAvail().x;
            ImGui::BeginDisabled(!w.available);
            if (ImGui::Selectable("##reward", false, 0, ImVec2(0, row_h))) open_twitch_chat(r->channel);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(280 * s);
                ImGui::TextUnformatted(w.title.c_str());
                if (!w.prompt.empty()) ImGui::TextDisabled("%s", w.prompt.c_str());
                if (w.sub_only) ImGui::TextDisabled("Subscribers only");
                ImGui::TextDisabled("%s", w.available ? "Click to redeem it on twitch.tv" : "Not available right now");
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
            if (ImGui::IsItemVisible()) {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                ImU32 col = w.available ? IM_COL32(230, 230, 235, 255) : IM_COL32(120, 120, 130, 255);
                float isz = 22 * s, ty = p.y + (row_h - line) * 0.5f;
                if (!w.image_url.empty())
                    if (auto img = images_.get(w.image_url); img->ready()) {
                        ImVec2 ip(p.x + 2 * s, p.y + (row_h - isz) * 0.5f);
                        dl->AddImage(img->frame(0), ip, ip + ImVec2(isz, isz));
                    }
                std::string cost = short_number(w.cost);
                float cx = p.x + width - ImGui::CalcTextSize(cost.c_str()).x - 4 * s;
                dl->AddText(ImVec2(cx, ty), col, cost.c_str());
                dl->PushClipRect(p, ImVec2(cx - 6 * s, p.y + row_h), true);
                draw_emoji_text(ImVec2(p.x + isz + 9 * s, ty), col, w.title, 0);
                dl->PopClipRect();
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
    }
    ImGui::EndPopup();
}
