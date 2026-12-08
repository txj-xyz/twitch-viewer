#include "http.hpp"
#include "util.hpp"

#include <atomic>
#include <curl/curl.h>

static std::atomic<bool> g_abort{false};

void http_global_init() { curl_global_init(CURL_GLOBAL_DEFAULT); }
void http_abort_all() { g_abort = true; }

std::string HttpResponse::describe() const {
    if (!error.empty()) return error;
    std::string s = "HTTP " + std::to_string(status);
    if (!body.empty()) s += ": " + body.substr(0, 200);
    return s;
}

namespace {
size_t write_cb(char* p, size_t s, size_t n, void* ud) {
    static_cast<std::string*>(ud)->append(p, s * n);
    return s * n;
}
int progress_cb(void*, curl_off_t, curl_off_t, curl_off_t, curl_off_t) { return g_abort.load() ? 1 : 0; }

// One easy handle per thread so connections (and TLS sessions) get reused.
struct ThreadHandle {
    CURL* h = nullptr;
    ~ThreadHandle() {
        if (h) curl_easy_cleanup(h);
    }
};
thread_local ThreadHandle t_handle;
}  // namespace

HttpResponse http_do(const HttpRequest& r) {
    HttpResponse res;
    if (g_abort) {
        res.error = "aborted";
        return res;
    }
    CURL*& h = t_handle.h;
    if (!h)
        h = curl_easy_init();
    else
        curl_easy_reset(h);
    if (!h) {
        res.error = "curl_easy_init failed";
        return res;
    }

    curl_easy_setopt(h, CURLOPT_URL, r.url.c_str());
    if (const char* ca = system_ca_bundle()) curl_easy_setopt(h, CURLOPT_CAINFO, ca);
#if defined(_WIN32)
    curl_easy_setopt(h, CURLOPT_SSL_OPTIONS, long(CURLSSLOPT_NATIVE_CA));  // Windows certificate store
#endif
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(h, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(h, CURLOPT_TIMEOUT, r.timeout_sec);
    curl_easy_setopt(h, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(h, CURLOPT_USERAGENT,
                     "Mozilla/5.0 (X11; Linux x86_64; rv:140.0) Gecko/20100101 Firefox/140.0");
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &res.body);
    curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, progress_cb);
    curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);

    curl_slist* hl = nullptr;
    for (auto& hd : r.headers) hl = curl_slist_append(hl, hd.c_str());
    if (hl) curl_easy_setopt(h, CURLOPT_HTTPHEADER, hl);

    if (r.method == "POST") {
        curl_easy_setopt(h, CURLOPT_POST, 1L);
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, r.body.c_str());
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE, (long)r.body.size());
    } else if (r.method != "GET") {
        curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, r.method.c_str());
        if (!r.body.empty()) {
            curl_easy_setopt(h, CURLOPT_POSTFIELDS, r.body.c_str());
            curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE, (long)r.body.size());
        }
    }

    CURLcode c = curl_easy_perform(h);
    if (c != CURLE_OK) res.error = curl_easy_strerror(c);
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &res.status);
    // Don't let the reused handle keep a pointer to our soon-to-be-freed header list.
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, nullptr);
    curl_slist_free_all(hl);
    return res;
}

std::string url_encode(std::string_view s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            out += char(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

std::string form_encode(const std::vector<std::pair<std::string, std::string>>& kv) {
    std::string out;
    for (auto& [k, v] : kv) {
        if (!out.empty()) out += '&';
        out += url_encode(k);
        out += '=';
        out += url_encode(v);
    }
    return out;
}
