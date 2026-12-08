#pragma once
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

std::string to_lower(std::string_view s);
bool istarts_with(std::string_view s, std::string_view prefix);
std::vector<std::string> split(std::string_view s, char sep);
std::string trim(std::string_view s);

// Monotonic seconds since program start.
double now_seconds();

// Open a URL (or folder) in the user's default handler, without a shell.
void open_url(const std::string& url);

// Where settings live (created if missing):
//   Linux:   $XDG_CONFIG_HOME/twitch-viewer, default ~/.config/twitch-viewer
//   macOS:   ~/Library/Application Support/twitch-viewer
//   Windows: %APPDATA%\twitch-viewer
std::string config_dir();

// A UTF-8 path as a filesystem path (Windows paths are UTF-16; the narrow APIs there use the ANSI code page).
std::filesystem::path fs_path(const std::string& utf8);

// The system's CA certificate bundle file (Debian/Arch, Fedora, openSUSE, macOS, ... paths), or nullptr.
// Needed when libraries were built elsewhere, e.g. inside the AppImage or the macOS app.
// Windows has no such file; there curl and the chat connection read the system certificate store.
const char* system_ca_bundle();

// Thread-safe portable versions of timegm(), gmtime_r() and localtime_r().
time_t utc_mktime(tm* t);
tm utc_time(time_t t);
tm local_time(time_t t);

// UTF-8 helpers
uint32_t utf8_decode(const char*& p, const char* end);
void utf8_append(std::string& out, uint32_t cp);
int utf8_len(unsigned char lead);

// "12345" -> "12.3K"
std::string format_count(int n);

// Lowercase channel login: strips '#', spaces and a twitch.tv/ URL prefix.
std::string normalize_login(std::string_view s);
