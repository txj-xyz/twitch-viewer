#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

std::string to_lower(std::string_view s);
bool istarts_with(std::string_view s, std::string_view prefix);
std::vector<std::string> split(std::string_view s, char sep);
std::string trim(std::string_view s);

// Monotonic seconds since program start.
double now_seconds();

// Open a URL in the user's default handler (xdg-open), without a shell.
void open_url(const std::string& url);

// ~/.config/twitch-viewer (created if missing).
std::string config_dir();

// The system's CA certificate bundle (Debian/Arch, Fedora, openSUSE, ... paths), or nullptr.
// Needed when libraries were built on another distro, e.g. inside the AppImage.
const char* system_ca_bundle();

// UTF-8 helpers
uint32_t utf8_decode(const char*& p, const char* end);
void utf8_append(std::string& out, uint32_t cp);
int utf8_len(unsigned char lead);

// "12345" -> "12.3K"
std::string format_count(int n);

// Lowercase channel login: strips '#', spaces and a twitch.tv/ URL prefix.
std::string normalize_login(std::string_view s);
