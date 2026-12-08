#pragma once
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct HttpRequest {
    std::string method = "GET";
    std::string url;
    std::vector<std::string> headers;
    std::string body;
    long timeout_sec = 20;
};

struct HttpResponse {
    long status = 0;
    std::string body;
    std::string error;  // transport error (empty if the request completed)
    bool ok() const { return error.empty() && status >= 200 && status < 300; }
    std::string describe() const;
};

void http_global_init();
void http_abort_all();  // make in-flight and future requests fail fast (shutdown)

// Blocking. Safe to call from any thread.
HttpResponse http_do(const HttpRequest& req);
inline HttpResponse http_get(std::string url, std::vector<std::string> headers = {}) {
    return http_do({"GET", std::move(url), std::move(headers), {}, 20});
}

std::string url_encode(std::string_view s);
std::string form_encode(const std::vector<std::pair<std::string, std::string>>& kv);
