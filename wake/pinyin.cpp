// SPDX-License-Identifier: GPL-3.0-or-later
#include "pinyin.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <vector>

namespace wake {
namespace pinyin_data {
struct HanziEntry {
    uint16_t offset;
    uint16_t syllable;
};
extern const char *const kValidTokens[];
extern const size_t kValidTokenCount;
extern const char *const kSyllablePool[];
extern const HanziEntry kHanziTable[];
extern const size_t kHanziTableCount;
}  // namespace pinyin_data

namespace {

bool decodeUtf8(const std::string &s, size_t &i, uint32_t &cp) {
    if (i >= s.size()) return false;
    const auto c0 = static_cast<unsigned char>(s[i]);
    if (c0 < 0x80) {
        cp = c0;
        i += 1;
        return true;
    }
    if ((c0 & 0xE0) == 0xC0 && i + 1 < s.size()) {
        const auto c1 = static_cast<unsigned char>(s[i + 1]);
        if ((c1 & 0xC0) != 0x80) return false;
        cp = ((c0 & 0x1Fu) << 6) | (c1 & 0x3Fu);
        i += 2;
        return cp >= 0x80;
    }
    if ((c0 & 0xF0) == 0xE0 && i + 2 < s.size()) {
        const auto c1 = static_cast<unsigned char>(s[i + 1]);
        const auto c2 = static_cast<unsigned char>(s[i + 2]);
        if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80) return false;
        cp = ((c0 & 0x0Fu) << 12) | ((c1 & 0x3Fu) << 6) | (c2 & 0x3Fu);
        i += 3;
        return cp >= 0x800;
    }
    if ((c0 & 0xF8) == 0xF0 && i + 3 < s.size()) {
        const auto c1 = static_cast<unsigned char>(s[i + 1]);
        const auto c2 = static_cast<unsigned char>(s[i + 2]);
        const auto c3 = static_cast<unsigned char>(s[i + 3]);
        if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80) return false;
        cp = ((c0 & 0x07u) << 18) | ((c1 & 0x3Fu) << 12) | ((c2 & 0x3Fu) << 6) | (c3 & 0x3Fu);
        i += 4;
        return cp >= 0x10000 && cp <= 0x10FFFF;
    }
    return false;
}

const char *lookupHanzi(uint32_t cp) {
    if (cp < 0x4E00 || cp > 0x9FFF) return nullptr;
    const uint16_t off = static_cast<uint16_t>(cp - 0x4E00);
    const auto *begin = pinyin_data::kHanziTable;
    const auto *end = begin + pinyin_data::kHanziTableCount;
    const auto *it = std::lower_bound(begin, end, off,
                                      [](const pinyin_data::HanziEntry &e, uint16_t v) { return e.offset < v; });
    if (it == end || it->offset != off) return nullptr;
    return pinyin_data::kSyllablePool[it->syllable];
}

std::string applyTone(const std::string &plainFinal, int tone) {
    if (tone < 1 || tone > 4) return plainFinal;
    static constexpr const char *kA[4] = {"ā", "á", "ǎ", "à"};
    static constexpr const char *kE[4] = {"ē", "é", "ě", "è"};
    static constexpr const char *kI[4] = {"ī", "í", "ǐ", "ì"};
    static constexpr const char *kO[4] = {"ō", "ó", "ǒ", "ò"};
    static constexpr const char *kU[4] = {"ū", "ú", "ǔ", "ù"};
    static constexpr const char *kV[4] = {"ǖ", "ǘ", "ǚ", "ǜ"};

    auto replaceAt = [&](size_t pos, const char *utf8) {
        std::string res = plainFinal.substr(0, pos);
        res += utf8;
        res += plainFinal.substr(pos + 1);
        return res;
    };

    if (size_t p = plainFinal.find('a'); p != std::string::npos) return replaceAt(p, kA[tone - 1]);
    if (size_t p = plainFinal.find('e'); p != std::string::npos) return replaceAt(p, kE[tone - 1]);
    if (size_t p = plainFinal.find("ou"); p != std::string::npos) return replaceAt(p, kO[tone - 1]);
    for (size_t p = plainFinal.size(); p > 0; --p) {
        const char ch = plainFinal[p - 1];
        if (ch == 'o') return replaceAt(p - 1, kO[tone - 1]);
        if (ch == 'i') return replaceAt(p - 1, kI[tone - 1]);
        if (ch == 'u') return replaceAt(p - 1, kU[tone - 1]);
        if (ch == 'v') return replaceAt(p - 1, kV[tone - 1]);
    }
    return plainFinal;
}

bool convertNumberedSyllable(const std::string &raw, std::vector<std::string> &out) {
    if (raw.empty()) return false;
    std::string lower;
    lower.reserve(raw.size());
    for (size_t i = 0; i < raw.size();) {
        if (i + 1 < raw.size() && static_cast<unsigned char>(raw[i]) == 0xC3 &&
            static_cast<unsigned char>(raw[i + 1]) == 0xBC) {
            lower.push_back('v');  // UTF-8 'ü' -> 'v'
            i += 2;
            continue;
        }
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (std::isalpha(c)) {
            lower.push_back(static_cast<char>(std::tolower(c)));
            ++i;
        } else if (std::isdigit(c) && i + 1 == raw.size()) {
            lower.push_back(static_cast<char>(c));
            ++i;
        } else {
            return false;
        }
    }
    int tone = 5;
    if (!lower.empty() && std::isdigit(static_cast<unsigned char>(lower.back()))) {
        tone = lower.back() - '0';
        lower.pop_back();
        if (tone < 1 || tone > 5) return false;
    }
    if (lower.empty()) return false;

    static constexpr const char *kInitials[] = {
        "zh", "ch", "sh", "b", "p", "m", "f", "d", "t", "n", "l",
        "g",  "k",  "h",  "j", "q", "x", "r", "z", "c", "s", "y", "w",
    };
    std::string ini;
    std::string fin = lower;
    for (const char *cand : kInitials) {
        const size_t len = std::strlen(cand);
        if (lower.size() > len && lower.compare(0, len, cand) == 0) {
            ini = cand;
            fin = lower.substr(len);
            break;
        }
    }
    // Sherpa tokens.txt uses u (not ü) after j/q/x/y, and keeps ü after n/l.
    if (ini == "j" || ini == "q" || ini == "x" || ini == "y") {
        std::replace(fin.begin(), fin.end(), 'v', 'u');
    }
    // Replace remaining 'v' with 'ü' for non-toned or pre-tone finals
    std::string toned = applyTone(fin, tone);
    std::string finalTok;
    for (char ch : toned) {
        if (ch == 'v') finalTok += "ü";
        else finalTok.push_back(ch);
    }

    if (!ini.empty()) {
        if (!isValidSherpaToken(ini) || !isValidSherpaToken(finalTok)) return false;
        out.push_back(ini);
        out.push_back(finalTok);
        return true;
    }
    if (!isValidSherpaToken(finalTok)) return false;
    out.push_back(finalTok);
    return true;
}

bool appendSpaceTokens(const char *syllable, std::vector<std::string> &out) {
    const char *p = syllable;
    while (*p) {
        while (*p == ' ') ++p;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ' ') ++p;
        std::string tok(start, static_cast<size_t>(p - start));
        if (!isValidSherpaToken(tok)) return false;
        out.push_back(std::move(tok));
    }
    return true;
}

std::string joinTokens(const std::vector<std::string> &tokens) {
    std::string out;
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (i) out.push_back(' ');
        out += tokens[i];
    }
    return out;
}

}  // namespace

bool isValidSherpaToken(const std::string &token) {
    const auto *begin = pinyin_data::kValidTokens;
    const auto *end = begin + pinyin_data::kValidTokenCount;
    const auto *it = std::lower_bound(begin, end, token.c_str(),
                                      [](const char *a, const char *b) { return std::strcmp(a, b) < 0; });
    return it != end && std::strcmp(*it, token.c_str()) == 0;
}

bool chineseToSherpaTokens(const std::string &text, std::string &outTokens, std::string *error) {
    std::vector<std::string> result;
    for (size_t i = 0; i < text.size();) {
        const size_t start = i;
        uint32_t cp = 0;
        if (!decodeUtf8(text, i, cp)) {
            if (error) *error = "invalid UTF-8 in wake word";
            return false;
        }
        if (cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' || cp == 0x3000) continue;
        const char *syl = lookupHanzi(cp);
        if (!syl || !appendSpaceTokens(syl, result)) {
            if (error) *error = "unsupported character in wake word: " + text.substr(start, i - start);
            return false;
        }
    }
    if (result.empty()) {
        if (error) *error = "wake word must contain at least one Chinese character";
        return false;
    }
    if (result.size() > 32) {
        if (error) *error = "wake word is too long";
        return false;
    }
    outTokens = joinTokens(result);
    return true;
}

bool normalizeSherpaTokens(const std::string &input, std::string &outTokens, std::string *error) {
    std::vector<std::string> result;
    size_t i = 0;
    while (i < input.size()) {
        while (i < input.size() && std::isspace(static_cast<unsigned char>(input[i]))) ++i;
        if (i >= input.size()) break;
        const size_t start = i;
        while (i < input.size() && !std::isspace(static_cast<unsigned char>(input[i]))) ++i;
        const std::string part = input.substr(start, i - start);

        // 1. Exact Sherpa token already (e.g. "x", "iǎo", "h", "óng", "ài")
        if (isValidSherpaToken(part)) {
            result.push_back(part);
            continue;
        }

        // 2. Numbered pinyin syllable (e.g. "xiao3", "hong2", "yue4", "lv4")
        if (convertNumberedSyllable(part, result)) {
            continue;
        }

        // 3. Chinese text chunk (e.g. "小红小红")
        std::string converted;
        if (chineseToSherpaTokens(part, converted, nullptr)) {
            if (!appendSpaceTokens(converted.c_str(), result)) {
                if (error) *error = "invalid token converted from: " + part;
                return false;
            }
            continue;
        }

        if (error) *error = "invalid pinyin or token: " + part;
        return false;
    }
    if (result.empty()) {
        if (error) *error = "wake word pronunciation must not be empty";
        return false;
    }
    if (result.size() > 32) {
        if (error) *error = "wake word is too long";
        return false;
    }
    outTokens = joinTokens(result);
    return true;
}

}  // namespace wake
