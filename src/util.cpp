#include "util.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

std::string to_lower(std::string_view s) {
    std::string r(s);
    for (auto& c : r)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return r;
}

bool istarts_with(std::string_view s, std::string_view prefix) {
    if (prefix.size() > s.size()) return false;
    for (size_t i = 0; i < prefix.size(); i++) {
        char a = s[i], b = prefix[i];
        if (a >= 'A' && a <= 'Z') a = char(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = char(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

std::vector<std::string> split(std::string_view s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        size_t p = s.find(sep, start);
        if (p == std::string_view::npos) {
            out.emplace_back(s.substr(start));
            break;
        }
        out.emplace_back(s.substr(start, p - start));
        start = p + 1;
    }
    return out;
}

std::string trim(std::string_view s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) b++;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) e--;
    return std::string(s.substr(b, e - b));
}

double now_seconds() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

std::filesystem::path fs_path(const std::string& utf8) {
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

static std::string path_utf8(const std::filesystem::path& p) {
    std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

void open_url(const std::string& url) {
    if (url.empty()) return;
#if defined(_WIN32)
    std::wstring w = fs_path(url).wstring();
    std::thread([w] { ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }).detach();
#else
#if defined(__APPLE__)
    static const char* opener = "open";
#else
    static const char* opener = "xdg-open";
#endif
    std::thread([url] {
        pid_t pid;
        const char* argv[] = {opener, url.c_str(), nullptr};
        if (posix_spawnp(&pid, opener, nullptr, nullptr, const_cast<char* const*>(argv), environ) == 0) {
            int status;
            waitpid(pid, &status, 0);
        }
    }).detach();
#endif
}

std::string config_dir() {
    namespace fs = std::filesystem;
    // TV_CONFIG_DIR: use this folder as is (tests). Unlike changing XDG_CONFIG_HOME, it doesn't leak into
    // the browser we open, which would otherwise start with a fresh profile.
    if (const char* d = std::getenv("TV_CONFIG_DIR"); d && *d) {
        std::error_code ec;
        fs::create_directories(fs_path(d), ec);
        return d;
    }
    fs::path base;
#if defined(_WIN32)
    if (const wchar_t* a = _wgetenv(L"APPDATA"); a && *a) base = a;
#elif defined(__APPLE__)
    if (const char* h = std::getenv("HOME"); h && *h) base = fs::path(h) / "Library" / "Application Support";
#else
    if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x)
        base = x;
    else if (const char* h = std::getenv("HOME"); h && *h)
        base = fs::path(h) / ".config";
#endif
    if (base.empty()) base = ".";
    fs::path dir = base / "twitch-viewer";
    std::error_code ec;
    if (fs::create_directories(dir, ec))  // new: only the user may read it (it will hold the login token)
        fs::permissions(dir, fs::perms::owner_all, ec);
    return path_utf8(dir);
}

time_t utc_mktime(tm* t) {
#if defined(_WIN32)
    return _mkgmtime(t);
#else
    return timegm(t);
#endif
}

tm utc_time(time_t t) {
    tm out{};
#if defined(_WIN32)
    gmtime_s(&out, &t);
#else
    gmtime_r(&t, &out);
#endif
    return out;
}

tm local_time(time_t t) {
    tm out{};
#if defined(_WIN32)
    localtime_s(&out, &t);
#else
    localtime_r(&t, &out);
#endif
    return out;
}

int utf8_len(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c >> 5) == 0x6) return 2;
    if ((c >> 4) == 0xE) return 3;
    if ((c >> 3) == 0x1E) return 4;
    return 1;
}

uint32_t utf8_decode(const char*& p, const char* end) {
    unsigned char c = (unsigned char)*p;
    int len = utf8_len(c);
    if (p + len > end) {
        p++;
        return 0xFFFD;
    }
    uint32_t cp;
    switch (len) {
    case 1: cp = c; break;
    case 2: cp = ((c & 0x1F) << 6) | (p[1] & 0x3F); break;
    case 3: cp = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); break;
    default: cp = ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F); break;
    }
    p += len;
    return cp;
}

void utf8_append(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += char(cp);
    } else if (cp < 0x800) {
        out += char(0xC0 | (cp >> 6));
        out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += char(0xE0 | (cp >> 12));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    } else {
        out += char(0xF0 | (cp >> 18));
        out += char(0x80 | ((cp >> 12) & 0x3F));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    }
}

std::string format_count(int n) {
    char buf[32];
    if (n >= 1000000)
        snprintf(buf, sizeof buf, "%.1fM", n / 1e6);
    else if (n >= 1000)
        snprintf(buf, sizeof buf, "%.1fK", n / 1e3);
    else
        snprintf(buf, sizeof buf, "%d", n);
    return buf;
}

std::string normalize_login(std::string_view s) {
    std::string t = trim(s);
    std::string_view v = t;
    for (std::string_view pre : {"https://", "http://", "www.", "m.", "twitch.tv/"})
        if (istarts_with(v, pre)) v.remove_prefix(pre.size());
    if (!v.empty() && v[0] == '#') v.remove_prefix(1);
    if (auto slash = v.find('/'); slash != std::string_view::npos) v = v.substr(0, slash);
    std::string out;
    for (char c : v) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')
            out += c;
        else if (c >= 'A' && c <= 'Z')
            out += char(c - 'A' + 'a');
    }
    return out;
}

const char* system_ca_bundle() {
    static const char* found = [] {
        static const char* paths[] = {
            "/etc/ssl/certs/ca-certificates.crt",                 // Debian, Ubuntu, Arch, Gentoo
            "/etc/pki/tls/certs/ca-bundle.crt",                   // Fedora, RHEL
            "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",  // Fedora, RHEL
            "/etc/ssl/ca-bundle.pem",                             // openSUSE
            "/var/lib/ca-certificates/ca-bundle.pem",             // openSUSE
            "/etc/ssl/cert.pem",                                  // macOS, Alpine, Void
        };
#if defined(_WIN32)
        (void)paths;
        return (const char*)nullptr;
#else
        for (const char* p : paths) {
            std::error_code ec;
            if (std::filesystem::file_size(p, ec) > 0 && !ec) return p;
        }
        return (const char*)nullptr;
#endif
    }();
    return found;
}
