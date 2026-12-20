// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
#include <vector>

#include "pcm.hpp"

namespace wake {

class SpeakerEngine {
public:
    virtual ~SpeakerEngine() = default;

    virtual std::string version() const = 0;
    virtual uint32_t featureVersion() const = 0;
    virtual size_t dimensions() const = 0;
    virtual bool embed(const PcmBuffer &keyword, std::vector<float> &out, std::string *error) = 0;
    virtual bool available() const = 0;
    virtual void warmup() {}
};

}  // namespace wake
