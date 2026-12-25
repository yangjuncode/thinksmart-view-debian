// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "energy_gate.hpp"

namespace wake {

struct KeywordHit {
    bool hit = false;
    std::string keyword;
    double score = 0.0;
    bool hasScore = false;
    SampleIndex anchor = 0;
    int64_t offsetMs = 0;
};

struct KwsStats {
    uint64_t shortRuns = 0;
    uint64_t threeFrameRuns = 0;
};

class KeywordSpotter {
public:
    virtual ~KeywordSpotter() = default;
    virtual std::string version() const = 0;
    virtual std::vector<std::string> keywords() const = 0;
    virtual void reset() = 0;
    virtual void feed(const GatedBlock &block) = 0;
    virtual void flush() {}
    virtual KeywordHit poll() = 0;
    virtual bool available() const { return true; }
    virtual std::string lastError() const { return {}; }
    virtual KwsStats stats() const { return {}; }
};

}  // namespace wake
