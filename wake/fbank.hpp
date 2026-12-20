// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstddef>
#include <vector>

#include "pcm.hpp"

namespace wake {

using Feature = std::array<float, 80>;

class Fbank {
public:
    std::vector<Feature> feed(const Sample *pcm, size_t count);
    void reset();

private:
    std::vector<Sample> pending_;
};

}  // namespace wake
