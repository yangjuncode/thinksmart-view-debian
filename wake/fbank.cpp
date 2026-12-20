// SPDX-License-Identifier: GPL-3.0-or-later
#include "fbank.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <utility>
#include <vector>

namespace wake {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr size_t kFrameSamples = 400;
constexpr size_t kFrameShift = 160;
constexpr size_t kFftSamples = 512;
constexpr size_t kBins = kFftSamples / 2 + 1;

double mel(double hz) { return 1127.0 * std::log1p(hz / 700.0); }

struct Tables {
    std::array<std::complex<double>, kFftSamples> twiddle;
    std::array<double, kFrameSamples> window;
    std::array<std::vector<std::pair<size_t, double>>, 80> weights;

    Tables() {
        for (size_t i = 0; i < kFftSamples; ++i) {
            const double angle = -2.0 * kPi * static_cast<double>(i) / static_cast<double>(kFftSamples);
            twiddle[i] = {std::cos(angle), std::sin(angle)};
        }
        // Povey window, np.hanning(400) ** .85
        for (size_t i = 0; i < kFrameSamples; ++i) {
            const double hann = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) /
                                                     static_cast<double>(kFrameSamples - 1));
            window[i] = std::pow(hann, 0.85);
        }
        const double low = mel(20.0), high = mel(8000.0);
        const double step = (high - low) / 81.0;
        for (size_t m = 0; m < 80; ++m) {
            const double centre = low + step * static_cast<double>(m + 1);
            for (size_t bin = 0; bin < kBins; ++bin) {
                const double hz = mel(static_cast<double>(bin) * 16000.0 / static_cast<double>(kFftSamples));
                double weight = 1.0 - std::fabs(hz - centre) / step;
                if (weight > 0.0) weights[m].emplace_back(bin, weight);
            }
        }
    }
};

const Tables &tables() {
    static const Tables instance;
    return instance;
}

void fft(std::array<std::complex<double>, kFftSamples> &data,
         const std::array<std::complex<double>, kFftSamples> &twiddle) {
    for (size_t i = 1, j = 0; i < kFftSamples; ++i) {
        size_t bit = kFftSamples >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(data[i], data[j]);
    }
    for (size_t length = 2; length <= kFftSamples; length <<= 1) {
        const size_t half = length / 2;
        const size_t stride = kFftSamples / length;
        for (size_t base = 0; base < kFftSamples; base += length) {
            for (size_t k = 0; k < half; ++k) {
                const std::complex<double> odd = twiddle[k * stride] * data[base + half + k];
                const std::complex<double> even = data[base + k];
                data[base + k] = even + odd;
                data[base + half + k] = even - odd;
            }
        }
    }
}

}  // namespace

void Fbank::reset() { pending_.clear(); }

std::vector<Feature> Fbank::feed(const Sample *pcm, size_t count) {
    std::vector<Feature> out;
    if (!pcm || count == 0) return out;

    pending_.insert(pending_.end(), pcm, pcm + count);
    const Tables &table = tables();
    std::array<std::complex<double>, kFftSamples> spectrum;

    size_t used = 0;
    while (pending_.size() - used >= kFrameSamples) {
        std::array<double, kFrameSamples> frame;
        for (size_t i = 0; i < kFrameSamples; ++i)
            frame[i] = static_cast<double>(pending_[used + i]);

        double mean = 0.0;
        for (double value : frame) mean += value;
        mean /= static_cast<double>(kFrameSamples);
        for (double &value : frame) value -= mean;
        for (size_t i = kFrameSamples - 1; i > 0; --i) frame[i] -= 0.97 * frame[i - 1];
        frame[0] *= 0.03;

        spectrum.fill({0.0, 0.0});
        for (size_t i = 0; i < kFrameSamples; ++i)
            spectrum[i] = std::complex<double>(frame[i] * table.window[i], 0.0);
        fft(spectrum, table.twiddle);

        Feature feature{};
        const double eps = static_cast<double>(std::numeric_limits<float>::epsilon());
        for (size_t m = 0; m < 80; ++m) {
            double power = 0.0;
            for (const auto &entry : table.weights[m]) power += std::norm(spectrum[entry.first]) * entry.second;
            if (power < eps) power = eps;
            feature[m] = static_cast<float>(std::log(power));
        }
        out.push_back(feature);
        used += kFrameShift;
    }

    if (used > 0) pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(used));
    return out;
}

}  // namespace wake
