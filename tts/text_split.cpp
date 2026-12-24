// SPDX-License-Identifier: GPL-3.0-or-later
#include "text_split.hpp"

#include <glib.h>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace tts {
namespace {
struct Utf8Text {
    std::vector<gunichar> chars;
    std::vector<size_t> byte_pos;
    std::vector<size_t> byte_len;
    bool valid = false;
};

Utf8Text decode_utf8(const std::string &text) {
    Utf8Text decoded;
    if (!g_utf8_validate(text.data(), static_cast<gssize>(text.size()), nullptr))
        return decoded;
    const char *at = text.data();
    const char *end = at + text.size();
    while (at < end) {
        const gunichar cp = g_utf8_get_char(at);
        decoded.byte_pos.push_back(static_cast<size_t>(at - text.data()));
        decoded.byte_len.push_back(static_cast<size_t>(g_utf8_next_char(at) - at));
        decoded.chars.push_back(cp);
        at = g_utf8_next_char(at);
    }
    decoded.valid = true;
    return decoded;
}

bool ascii_digit(gunichar cp) {
    return cp >= '0' && cp <= '9';
}

bool ascii_alpha(gunichar cp) {
    return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
}

bool terminal_punctuation(gunichar cp) {
    switch (cp) {
    case '.':
    case '!':
    case '?':
    case ';':
    case 0x3002: // ideographic full stop
    case 0xff01: // fullwidth exclamation mark
    case 0xff1f: // fullwidth question mark
    case 0xff1b: // fullwidth semicolon
        return true;
    default:
        return false;
    }
}

bool closing_punctuation(gunichar cp) {
    switch (cp) {
    case '"':
    case '\'':
    case ')':
    case ']':
    case '}':
    case 0x2019:
    case 0x201d:
    case 0x300b:
    case 0x300d:
    case 0x300f:
    case 0x3011:
        return true;
    default:
        return false;
    }
}

bool abbreviation_dot(const Utf8Text &text, size_t index) {
    if (text.chars[index] != '.')
        return false;
    size_t begin = index;
    while (begin > 0 && ascii_alpha(text.chars[begin - 1]))
        --begin;
    if (begin == index)
        return false;
    std::string word;
    for (size_t i = begin; i < index; ++i)
        word.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(text.chars[i]))));
    static const char *const abbreviations[] = {
        "dr", "mr", "mrs", "ms", "prof", "st", "vs", "jr", "sr",
    };
    for (const char *abbreviation : abbreviations) {
        if (word == abbreviation)
            return true;
    }
    return false;
}

bool split_after(const Utf8Text &text, size_t index) {
    const gunichar cp = text.chars[index];
    if (!terminal_punctuation(cp))
        return false;
    if (cp != '.')
        return true;
    if (index > 0 && index + 1 < text.chars.size() &&
        ascii_digit(text.chars[index - 1]) && ascii_digit(text.chars[index + 1]))
        return false;
    return !abbreviation_dot(text, index);
}

std::string slice_bytes(const std::string &text, const Utf8Text &decoded, size_t begin, size_t end) {
    if (begin >= end)
        return {};
    const size_t first = decoded.byte_pos[begin];
    const size_t last = decoded.byte_pos[end - 1] + decoded.byte_len[end - 1];
    return text.substr(first, last - first);
}

std::vector<std::string> sentence_split(const std::string &text, const Utf8Text &decoded) {
    std::vector<std::string> result;
    size_t begin = 0;
    size_t index = 0;
    while (index < decoded.chars.size() && g_unichar_isspace(decoded.chars[index]))
        ++index;
    begin = index;
    for (; index < decoded.chars.size(); ++index) {
        if (!split_after(decoded, index))
            continue;
        size_t end = index + 1;
        while (end < decoded.chars.size() && terminal_punctuation(decoded.chars[end]))
            ++end;
        while (end < decoded.chars.size() && closing_punctuation(decoded.chars[end]))
            ++end;
        std::string segment = slice_bytes(text, decoded, begin, end);
        if (!segment.empty())
            result.push_back(segment);
        index = end - 1;
        begin = end;
        while (begin < decoded.chars.size() && g_unichar_isspace(decoded.chars[begin]))
            ++begin;
        index = begin - 1;
    }
    if (begin < decoded.chars.size()) {
        std::string segment = slice_bytes(text, decoded, begin, decoded.chars.size());
        if (!segment.empty())
            result.push_back(segment);
    }
    return result;
}

std::vector<std::string> hard_split(const std::string &segment, size_t max_chars) {
    const Utf8Text decoded = decode_utf8(segment);
    if (!decoded.valid || decoded.chars.size() <= max_chars)
        return {segment};

    std::vector<std::string> out;
    size_t begin = 0;
    while (begin < decoded.chars.size()) {
        const size_t remaining = decoded.chars.size() - begin;
        if (remaining <= max_chars) {
            out.push_back(slice_bytes(segment, decoded, begin, decoded.chars.size()));
            break;
        }
        size_t end = begin + max_chars;
        const size_t floor = begin + max_chars / 2;
        for (size_t candidate = end; candidate > floor; --candidate) {
            if (g_unichar_isspace(decoded.chars[candidate - 1])) {
                end = candidate - 1;
                break;
            }
        }
        if (end == begin)
            end = begin + max_chars;
        std::string piece = slice_bytes(segment, decoded, begin, end);
        if (piece.empty())
            piece = slice_bytes(segment, decoded, begin, begin + max_chars);
        out.push_back(piece);
        begin += utf8_length(piece);
        while (begin < decoded.chars.size() && g_unichar_isspace(decoded.chars[begin]))
            ++begin;
    }
    return out;
}

size_t segment_limit(const std::string &language) {
    return language == "zh" ? 75 : 230;
}
} // namespace

size_t utf8_length(const std::string &text) {
    if (!g_utf8_validate(text.data(), static_cast<gssize>(text.size()), nullptr))
        return 0;
    return static_cast<size_t>(g_utf8_strlen(text.data(), static_cast<gssize>(text.size())));
}

SplitResult split_tts_text(const std::string &text, const std::string &language, size_t max_segments) {
    SplitResult result;
    if (language != "zh" && language != "en") {
        result.error_code = "invalid_request";
        result.message = "language must be zh or en";
        return result;
    }
    const Utf8Text decoded = decode_utf8(text);
    if (!decoded.valid) {
        result.error_code = "invalid_request";
        result.message = "text is not valid UTF-8";
        return result;
    }

    std::vector<std::string> pieces;
    for (const std::string &sentence : sentence_split(text, decoded)) {
        for (std::string &piece : hard_split(sentence, segment_limit(language)))
            pieces.push_back(std::move(piece));
    }
    if (pieces.empty()) {
        result.error_code = "invalid_request";
        result.message = "text is empty";
        return result;
    }
    if (pieces.size() > max_segments) {
        result.error_code = "text_too_long";
        result.message = "text exceeds the segment limit";
        return result;
    }
    result.ok = true;
    result.segments = std::move(pieces);
    return result;
}

} // namespace tts
