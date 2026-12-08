#pragma once
#include <string>
#include <string_view>
#include <vector>

struct TextPiece {
    std::string text;
    bool emoji = false;
    std::string code;  // twemoji file name, e.g. "1f469-200d-1f4bb"
};

// Splits a run of text into plain-text and emoji pieces.
std::vector<TextPiece> split_emoji(std::string_view text);

std::string twemoji_url(const std::string& code);
