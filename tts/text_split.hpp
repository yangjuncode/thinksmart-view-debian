// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace tts {

struct SplitResult {
    bool ok = false;
    std::string error_code;
    std::string message;
    std::vector<std::string> segments;
};

size_t utf8_length(const std::string &text);
SplitResult split_tts_text(const std::string &text, const std::string &language,
                           size_t max_segments = 16);

} // namespace tts
