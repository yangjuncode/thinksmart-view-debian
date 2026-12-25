// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <deque>
#include <string>
#include <vector>

#include "kws_engine.hpp"

struct SherpaOnnxKeywordSpotter;
struct SherpaOnnxOnlineStream;

namespace wake {

std::string defaultSherpaModelDir();
bool sherpaAvailable(std::string *reason = nullptr);

class SherpaSpotter final : public KeywordSpotter {
public:
    SherpaSpotter(std::string modelDir, double keywordsScore, double keywordsThreshold,
                  std::string keyword = "xiaohong",
                  std::string keywordTokens = "x iǎo h óng x iǎo h óng", int numThreads = 2);
    ~SherpaSpotter() override;

    SherpaSpotter(const SherpaSpotter &) = delete;
    SherpaSpotter &operator=(const SherpaSpotter &) = delete;

    std::string version() const override { return "sherpa-zipformer-kws-3.3M"; }
    std::vector<std::string> keywords() const override { return {keyword_}; }
    void reset() override;
    void feed(const GatedBlock &block) override;
    void flush() override;
    KeywordHit poll() override;
    bool available() const override { return kws_ != nullptr && stream_ != nullptr; }
    std::string lastError() const override { return error_; }

private:
    void drainStream(SampleIndex anchor);

    std::string keyword_;
    std::string keywordsBuf_;
    std::string error_;
    const SherpaOnnxKeywordSpotter *kws_ = nullptr;
    const SherpaOnnxOnlineStream *stream_ = nullptr;
    SampleIndex lastAnchor_ = 0;
    std::vector<float> scratch_;
    std::deque<KeywordHit> hits_;
};

}  // namespace wake
