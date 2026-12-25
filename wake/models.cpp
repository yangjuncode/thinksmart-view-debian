// SPDX-License-Identifier: GPL-3.0-or-later
#include "models.hpp"

#include <array>
#include <cmath>
#include <cstring>
#include <limits>

#include <ncnn/mat.h>
#include <ncnn/net.h>

namespace wake {
namespace {

constexpr int64_t kMinKeywordMs = 400;
constexpr int64_t kMaxKeywordMs = 1350;
constexpr size_t kCampDimensions = 192;

std::string joinPath(const std::string &dir, const std::string &name, const char *suffix) {
    if (dir.empty()) return name + suffix;
    if (dir.back() == '/') return dir + name + suffix;
    return dir + "/" + name + suffix;
}

bool load(ncnn::Net &net, const std::string &dir, const std::string &name, bool fp16, std::string *error) {
    const std::string param = joinPath(dir, name, ".param");
    const std::string model = joinPath(dir, name, ".bin");
    net.opt.num_threads = 1;
    net.opt.use_vulkan_compute = false;
    net.opt.use_fp16_packed = false;
    net.opt.use_fp16_arithmetic = false;
    net.opt.use_fp16_storage = fp16;
    net.opt.use_bf16_storage = false;
    net.opt.use_int8_inference = false;
    net.opt.use_int8_packed = false;
    net.opt.use_int8_storage = false;
    net.opt.use_int8_arithmetic = false;
    if (net.load_param(param.c_str()) != 0) {
        if (error) *error = "cannot load " + param;
        return false;
    }
    if (net.load_model(model.c_str()) != 0) {
        if (error) *error = "cannot load " + model;
        return false;
    }
    return true;
}

bool finite(const std::vector<float> &values) {
    for (float value : values)
        if (!std::isfinite(value)) return false;
    return true;
}

bool readMat(const ncnn::Mat &mat, std::vector<float> &out) {
    if (mat.empty() || (mat.dims != 1 && mat.dims != 2)) return false;
    if (mat.elempack != 1 || mat.elemsize != sizeof(float)) return false;
    if (mat.w <= 0 || mat.h <= 0) return false;
    out.resize(static_cast<size_t>(mat.w) * static_cast<size_t>(mat.h));
    std::memcpy(out.data(), mat.data, out.size() * sizeof(float));
    return finite(out);
}

}  // namespace

struct CampPlus::Impl {
    ncnn::Net net;
};

CampPlus::CampPlus(const std::string &dir, bool fp16, const std::string &version)
    : impl_(new Impl), version_(version) {
    std::string error;
    if (!load(impl_->net, dir, "campplus", fp16, &error)) {
        error_ = error;
        return;
    }
    ready_ = true;
}

CampPlus::~CampPlus() = default;

bool CampPlus::available() const { return ready_; }

std::string CampPlus::lastError() const { return error_; }

std::string CampPlus::version() const { return version_; }

uint32_t CampPlus::featureVersion() const { return 1; }

size_t CampPlus::dimensions() const { return kCampDimensions; }

std::vector<float> CampPlus::infer(const std::vector<Feature> &features) {
    if (!ready_ || features.empty()) return {};
    if (features.size() > static_cast<size_t>(std::numeric_limits<int>::max())) return {};

    const int frames = static_cast<int>(features.size());
    ncnn::Mat in0(80, frames, sizeof(float));
    if (in0.empty()) {
        error_ = "cannot allocate the model input";
        return {};
    }
    for (int t = 0; t < frames; ++t)
        for (int m = 0; m < 80; ++m) in0.row(t)[m] = features[static_cast<size_t>(t)][static_cast<size_t>(m)];

    ncnn::Extractor ex = impl_->net.create_extractor();
    if (ex.input("in0", in0) != 0) {
        error_ = "model input refused";
        return {};
    }
    ncnn::Mat out0;
    if (ex.extract("out0", out0) != 0) {
        error_ = "model extraction failed";
        return {};
    }
    std::vector<float> result;
    if (!readMat(out0, result) || result.size() != kCampDimensions) {
        error_ = "unexpected embedding shape";
        return {};
    }
    return result;
}

bool CampPlus::embed(const PcmBuffer &keyword, std::vector<float> &out, std::string *error) {
    out.clear();
    if (!ready_) {
        if (error) *error = error_.empty() ? "model unavailable" : error_;
        return false;
    }
    const int64_t samples = static_cast<int64_t>(keyword.size());
    if (samples < ms(kMinKeywordMs) || samples > ms(kMaxKeywordMs)) {
        error_ = "keyword length out of range";
        if (error) *error = error_;
        return false;
    }

    Fbank fbank;
    std::vector<Feature> features = fbank.feed(keyword.data(), keyword.size());
    if (features.size() < 2) {
        error_ = "not enough frames";
        if (error) *error = error_;
        return false;
    }

    std::array<double, 80> mean{};
    for (const Feature &feature : features)
        for (size_t m = 0; m < 80; ++m) mean[m] += static_cast<double>(feature[m]);
    for (size_t m = 0; m < 80; ++m) mean[m] /= static_cast<double>(features.size());
    for (Feature &feature : features)
        for (size_t m = 0; m < 80; ++m) feature[m] -= static_cast<float>(mean[m]);

    std::vector<float> vector = infer(features);
    if (vector.empty()) {
        if (error) *error = error_.empty() ? "model inference failed" : error_;
        return false;
    }

    double norm = 0.0;
    for (float value : vector) norm += static_cast<double>(value) * value;
    norm = std::sqrt(norm);
    if (!(norm > 0.0)) {
        if (error) *error = "empty embedding";
        return false;
    }
    for (float &value : vector) value = static_cast<float>(static_cast<double>(value) / norm);
    if (!finite(vector)) {
        if (error) *error = "non-finite embedding";
        return false;
    }
    out = std::move(vector);
    return true;
}

}  // namespace wake
