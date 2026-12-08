#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "tasks.hpp"

struct IrcMessage {
    std::unordered_map<std::string, std::string> tags;
    std::string prefix;
    std::string command;
    std::vector<std::string> params;

    std::string tag(const char* key) const {
        auto it = tags.find(key);
        return it == tags.end() ? std::string() : it->second;
    }
    std::string nick() const { return prefix.substr(0, prefix.find('!')); }
    std::string param(size_t i) const { return i < params.size() ? params[i] : std::string(); }
};

IrcMessage parse_irc(std::string_view line);

// Twitch chat over IRC/TLS (irc.chat.twitch.tv:6697). Joins any number of channels on one connection.
// All socket work happens on a private thread; callbacks are invoked on the UI thread via MainQueue.
class ChatClient {
public:
    explicit ChatClient(MainQueue& mq) : mq_(mq) {}
    ~ChatClient() { stop(); }

    void start();
    void stop();

    // Empty login/token = anonymous (read-only). Forces a reconnect.
    void set_credentials(const std::string& login, const std::string& token);
    // The set of channels to be in; joins/parts are diffed on the chat thread.
    void set_channels(const std::vector<std::string>& channels);
    void send_message(const std::string& channel, const std::string& text);

    bool authenticated() const;

    std::function<void(const IrcMessage&)> on_message;
    std::function<void(const std::string&)> on_status;

private:
    void run();
    void post_status(const std::string& s);

    MainQueue& mq_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> reconnect_{false};

    mutable std::mutex m_;
    std::string login_, token_;
    std::vector<std::string> want_channels_;
    std::vector<std::pair<std::string, std::string>> outbox_;  // channel, text
};
