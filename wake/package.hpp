// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>

namespace wake {
struct Package {
    std::string directory;
    std::string version;
    int64_t offsetMs = 0;
    bool calibrated = false;
    bool speaker = false;
    double threshold = 0.65;
    int64_t confirmMs = 40;
    int64_t dedupMs = 1200;
    std::string kwsSha;
    std::string speakerSha;
};

Package loadPackage(const std::string &directory);
}
