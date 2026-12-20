// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "fbank.hpp"
#include "kws_engine.hpp"
#include "speaker_engine.hpp"

namespace wake {

class Mdtc {
public:
    explicit Mdtc(const std::string &dir, bool fp16 = false);
    ~Mdtc();
    Mdtc(const Mdtc &) = delete;
    Mdtc &operator=(const Mdtc &) = delete;

    bool available() const;
    void reset();
    std::vector<float> infer(const std::vector<Feature> &features);
    std::vector<float> cache() const;
    std::string lastError() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool ready_ = false;
    std::string error_;
};

class CampPlus final : public SpeakerEngine {
public:
    explicit CampPlus(const std::string &dir, bool fp16 = false, const std::string &version = {});
    ~CampPlus() override;
    CampPlus(const CampPlus &) = delete;
    CampPlus &operator=(const CampPlus &) = delete;

    std::vector<float> infer(const std::vector<Feature> &features);

    std::string version() const override;
    uint32_t featureVersion() const override;
    size_t dimensions() const override;
    bool embed(const PcmBuffer &keyword, std::vector<float> &out, std::string *error) override;
    bool available() const override;
    std::string lastError() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool ready_ = false;
    std::string error_;
    std::string version_;
};

class WakeSpotter final : public KeywordSpotter {
public:
    WakeSpotter(const std::string &dir, double threshold, int64_t confirmMs, int64_t offsetMs,
                bool fp16 = false, const std::string &keyword = "xiaohong", const std::string &version = {});
    ~WakeSpotter() override;
    WakeSpotter(const WakeSpotter &) = delete;
    WakeSpotter &operator=(const WakeSpotter &) = delete;

    std::string version() const override;
    std::vector<std::string> keywords() const override;
    void reset() override;
    void feed(const GatedBlock &block) override;
    KeywordHit poll() override;
    bool available() const override;
    std::string lastError() const override;
    KwsStats stats() const override { return stats_; }

private:
    void clearQueues();
    void drain();
    void markUnavailable();

    Fbank fbank_;
    std::unique_ptr<Mdtc> mdtc_;
    double threshold_ = 0.0;
    int64_t confirmFrames_ = 1;
    int64_t offsetMs_ = 0;
    std::vector<Feature> pending_;
    std::deque<KeywordHit> hits_;
    std::string error_;
    std::string keyword_;
    std::string version_;
    SampleIndex streamStart_ = 0;
    SampleIndex expected_ = 0;
    uint64_t baseFrame_ = 0;
    size_t consecutive_ = 0;
    double peak_ = 0.0;
    SampleIndex firstEnd_ = 0;
    bool streaming_ = false;
    bool latched_ = false;
    bool failed_ = false;
    KwsStats stats_;
};

}  // namespace wake
