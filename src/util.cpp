#include "util.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>

extern char** environ;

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

void open_url(const std::string& url) {
    if (url.empty()) return;
    std::thread([url] {
        pid_t pid;
        const char* argv[] = {"xdg-open", url.c_str(), nullptr};
        if (posix_spawnp(&pid, "xdg-open", nullptr, nullptr, const_cast<char* const*>(argv), environ) == 0) {
            int status;
            waitpid(pid, &status, 0);
        }
    }).detach();
}

std::string config_dir() {
    std::string base;
    if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x)
        base = x;
    else if (const char* h = std::getenv("HOME"))
        base = std::string(h) + "/.config";
    else
        base = ".";
    std::string dir = base + "/twitch-viewer";
    mkdir(base.c_str(), 0755);
    mkdir(dir.c_str(), 0700);
    return dir;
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
            "/etc/ssl/cert.pem",                                  // Alpine, Void
        };
        for (const char* p : paths) {
            struct stat st;
            if (stat(p, &st) == 0 && st.st_size > 0) return p;
        }
        return (const char*)nullptr;
    }();
    return found;
}
