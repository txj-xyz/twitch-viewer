#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "tasks.hpp"
#include "twitch.hpp"

// Reads one push message (the "pubsub" string) into a poll or prediction. False: something else.
bool parse_vote_event(const std::string& pubsub, twitch::Vote& out);

// Live polls and predictions, pushed over the anonymous WebSocket that twitch.tv itself listens on
// (hermes.twitch.tv). Read-only: nothing about the signed-in account is sent.
// The socket lives on a private thread; callbacks run on the UI thread via MainQueue.
class EventClient {
public:
    explicit EventClient(MainQueue& mq) : mq_(mq) {}
    ~EventClient() { stop(); }

    void start();
    void stop();
    // Twitch channel ids to follow. The connection is only open while there is at least one.
    void set_channels(const std::vector<std::string>& ids);
    bool connected() const { return connected_; }

    std::function<void(const std::string& channel_id, const twitch::Vote&)> on_vote;
    std::function<void()> on_connected;  // also after a reconnect: messages may have been missed

private:
    void run();
    void session();  // one connection, until it fails or isn't needed

    MainQueue& mq_;
    std::thread thread_;
    std::atomic<bool> stop_{false}, connected_{false};
    std::mutex m_;
    std::vector<std::string> want_;
};
