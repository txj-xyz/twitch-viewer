#include "emoji.hpp"

#include <algorithm>
#include <cstdio>

#include "util.hpp"

namespace {

bool is_regional(uint32_t c) { return c >= 0x1F1E6 && c <= 0x1F1FF; }
bool is_modifier(uint32_t c) {
    return c == 0xFE0F || (c >= 0x1F3FB && c <= 0x1F3FF) || (c >= 0xE0020 && c <= 0xE007F);
}

// BMP code points that render as emoji by default (Emoji_Presentation=Yes).
bool bmp_default_emoji(uint32_t c) {
    static const uint32_t list[] = {
        0x231A, 0x231B, 0x23E9, 0x23EA, 0x23EB, 0x23EC, 0x23F0, 0x23F3, 0x25FD, 0x25FE, 0x2614, 0x2615,
        0x2648, 0x2649, 0x264A, 0x264B, 0x264C, 0x264D, 0x264E, 0x264F, 0x2650, 0x2651, 0x2652, 0x2653,
        0x267F, 0x2693, 0x26A1, 0x26AA, 0x26AB, 0x26BD, 0x26BE, 0x26C4, 0x26C5, 0x26CE, 0x26D4, 0x26EA,
        0x26F2, 0x26F3, 0x26F5, 0x26FA, 0x26FD, 0x2705, 0x270A, 0x270B, 0x2728, 0x274C, 0x274E, 0x2753,
        0x2754, 0x2755, 0x2757, 0x2795, 0x2796, 0x2797, 0x27B0, 0x27BF, 0x2B1B, 0x2B1C, 0x2B50, 0x2B55};
    return std::binary_search(std::begin(list), std::end(list), c);
}

// BMP code points that become emoji when followed by U+FE0F.
bool bmp_maybe_emoji(uint32_t c) {
    return c == 0xA9 || c == 0xAE || c == 0x203C || c == 0x2049 || c == 0x2122 || c == 0x2139 ||
           (c >= 0x2194 && c <= 0x21AA) || (c >= 0x2300 && c <= 0x23FF) || c == 0x24C2 ||
           (c >= 0x25AA && c <= 0x25FE) || (c >= 0x2600 && c <= 0x27BF) || c == 0x2934 || c == 0x2935 ||
           (c >= 0x2B05 && c <= 0x2B55) || c == 0x3030 || c == 0x303D || c == 0x3297 || c == 0x3299;
}

bool is_pictographic(uint32_t c) { return (c >= 0x1F000 && c <= 0x1FAFF) || bmp_default_emoji(c); }

// Returns length (in code points) of the emoji cluster starting at i, or 0.
size_t emoji_len(const std::vector<uint32_t>& cps, size_t i) {
    size_t n = cps.size();
    uint32_t c = cps[i];
    uint32_t next = i + 1 < n ? cps[i + 1] : 0;

    if ((c >= '0' && c <= '9') || c == '#' || c == '*') {  // keycaps
        if (next == 0x20E3) return 2;
        if (next == 0xFE0F && i + 2 < n && cps[i + 2] == 0x20E3) return 3;
        return 0;
    }
    if (is_regional(c)) return is_regional(next) ? 2 : 1;
    if (!(is_pictographic(c) || (bmp_maybe_emoji(c) && next == 0xFE0F))) return 0;

    size_t j = i + 1;
    while (true) {
        while (j < n && is_modifier(cps[j])) j++;
        if (j + 1 < n && cps[j] == 0x200D && (is_pictographic(cps[j + 1]) || bmp_maybe_emoji(cps[j + 1]))) {
            j += 2;
            continue;
        }
        break;
    }
    return j - i;
}

std::string twemoji_code(const uint32_t* cps, size_t len) {
    bool has_zwj = std::find(cps, cps + len, 0x200D) != cps + len;
    std::string out;
    char buf[16];
    for (size_t k = 0; k < len; k++) {
        if (!has_zwj && cps[k] == 0xFE0F) continue;
        snprintf(buf, sizeof buf, "%x", cps[k]);
        if (!out.empty()) out += '-';
        out += buf;
    }
    return out;
}

}  // namespace

std::vector<TextPiece> split_emoji(std::string_view text) {
    std::vector<TextPiece> out;
    // Fast path: pure ASCII can't contain emoji (keycaps need U+20E3).
    bool ascii = std::all_of(text.begin(), text.end(), [](char c) { return (unsigned char)c < 0x80; });
    if (ascii) {
        if (!text.empty()) out.push_back({std::string(text), false, {}});
        return out;
    }

    std::vector<uint32_t> cps;
    std::vector<size_t> offs;
    const char* p = text.data();
    const char* end = p + text.size();
    while (p < end) {
        offs.push_back(size_t(p - text.data()));
        cps.push_back(utf8_decode(p, end));
    }
    offs.push_back(text.size());

    size_t plain_start = 0;
    for (size_t i = 0; i < cps.size();) {
        size_t len = emoji_len(cps, i);
        if (!len) {
            i++;
            continue;
        }
        if (i > plain_start) out.push_back({std::string(text.substr(offs[plain_start], offs[i] - offs[plain_start])), false, {}});
        out.push_back({std::string(text.substr(offs[i], offs[i + len] - offs[i])), true, twemoji_code(&cps[i], len)});
        i += len;
        plain_start = i;
    }
    if (plain_start < cps.size())
        out.push_back({std::string(text.substr(offs[plain_start])), false, {}});
    return out;
}

std::string twemoji_url(const std::string& code) {
    return "https://cdn.jsdelivr.net/gh/jdecked/twemoji@latest/assets/72x72/" + code + ".png";
}
