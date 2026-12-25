// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "fbank.hpp"
#include "speaker_engine.hpp"

namespace wake {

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

}  // namespace wake
