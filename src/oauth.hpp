#pragma once
// Browser sign-in (Twitch's implicit grant flow). The app opens Twitch's authorize page in the
// browser; once the user approves, Twitch redirects the browser to http://localhost:<port>/ with the
// token in the URL fragment. A tiny page served by this listener hands the fragment back to us.
#include <atomic>
#include <functional>
#include <string>
#include <thread>

#include "net.hpp"

namespace oauth {

// Must match an OAuth Redirect URL registered on the Twitch app.
inline constexpr int kPort = 17563;
std::string redirect_uri();  // "http://localhost:17563"

struct Result {
    std::string access_token;  // set on success
    std::string error;         // otherwise a message for the user
};

class Listener {
public:
    ~Listener() { stop(); }

    // Starts listening and returns the authorize URL to open in the browser ("" and err on failure,
    // e.g. when the port is taken). done is called once, on the listener's thread, with the token or
    // an error; it is not called after stop().
    std::string start(const std::string& client_id, const std::string& scopes, std::function<void(Result)> done,
                      std::string& err);
    void stop();
    bool running() const { return thread_.joinable(); }

private:
    void loop();
    // Returns true once the sign-in has finished (successfully or not).
    bool handle(sock_t fd);

    sock_t fds_[2] = {kNoSocket, kNoSocket};  // IPv4 and IPv6 loopback
    std::string state_;
    std::function<void(Result)> done_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
};

}  // namespace oauth
