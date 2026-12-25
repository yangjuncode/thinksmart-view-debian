// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

namespace wake {

// Convert UTF-8 Chinese text (e.g. "小红小红") to space-separated Sherpa KWS tokens
// (e.g. "x iǎo h óng x iǎo h óng").
bool chineseToSherpaTokens(const std::string &text, std::string &outTokens, std::string *error = nullptr);

// Parse and normalize a wake word pronunciation into space-separated Sherpa KWS tokens.
// Accepts:
//   - Chinese characters: "小红小红"
//   - Numbered pinyin:    "xiao3 hong2 xiao3 hong2" (use 'v' for 'ü', tone 1-5)
//   - Sherpa tokens:      "x iǎo h óng x iǎo h óng"
// Validates every resulting token against the Sherpa WenetSpeech KWS vocabulary.
bool normalizeSherpaTokens(const std::string &input, std::string &outTokens, std::string *error = nullptr);

bool isValidSherpaToken(const std::string &token);

}  // namespace wake
