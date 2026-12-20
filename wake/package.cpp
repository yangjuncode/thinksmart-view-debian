// SPDX-License-Identifier: GPL-3.0-or-later
#include "package.hpp"
#include "models.hpp"

#include <glib.h>
#include <json-c/json.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <numeric>
#include <stdexcept>

namespace wake {
namespace {
namespace fs = std::filesystem;
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;

void require(bool valid, const std::string &reason) {
    if (!valid) throw std::runtime_error("Invalid wake package: " + reason);
}

json_object *field(json_object *object, const char *name) {
    json_object *value = nullptr;
    require(json_object_object_get_ex(object, name, &value), name);
    return value;
}

void check(json_object *object, const char *key, const char *expected) {
    Json value(json_tokener_parse(expected), json_object_put);
    require(value && json_object_equal(field(object, key), value.get()), key);
}

std::string checksum(const fs::path &file) {
    require(fs::is_regular_file(fs::symlink_status(file)) && fs::file_size(file) <= 64 * 1024 * 1024,
            file.filename().string());
    std::unique_ptr<GChecksum, decltype(&g_checksum_free)> sum(g_checksum_new(G_CHECKSUM_SHA256), g_checksum_free);
    std::ifstream in(file, std::ios::binary);
    char buffer[16384];
    while (in) {
        in.read(buffer, sizeof(buffer));
        g_checksum_update(sum.get(), reinterpret_cast<const guchar *>(buffer), in.gcount());
    }
    require(in.eof() && !in.bad(), "read failed");
    return g_checksum_get_string(sum.get());
}

std::vector<Feature> probe(size_t n) {
    std::vector<Feature> frames(n);
    size_t index = 0;
    for (auto &frame : frames)
        for (auto &value : frame) value = static_cast<float>(index++ % 17);
    return frames;
}

double norm(const std::vector<float> &values) {
    return std::sqrt(std::inner_product(values.begin(), values.end(), values.begin(), 0.0));
}

fs::path approvalFile() {
#ifdef WAKE_TEST_ALLOW_EUID
    return fs::path(g_get_user_runtime_dir()) / "thinksmart-wakeword.approved";
#else
    return fs::path("/etc/thinksmart-wakeword.approved");
#endif
}

bool approvedVersion(const std::string &version) {
    const fs::path path = approvalFile();
    struct stat st;
    if (lstat(path.c_str(), &st) != 0) return false;
#ifdef WAKE_TEST_ALLOW_EUID
    const uid_t expected = geteuid();
#else
    const uid_t expected = 0;
#endif
    if (!S_ISREG(st.st_mode) || S_ISLNK(st.st_mode) || st.st_nlink != 1 || st.st_uid != expected ||
        (st.st_mode & (S_IWGRP | S_IWOTH)) != 0 || static_cast<uint64_t>(st.st_size) > 64 * 1024)
        return false;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == version) return true;
    }
    return false;
}

void verifyNumbers(json_object *expected, size_t referenceCount, const std::vector<float> &values,
                   size_t valueCount, double tolerance) {
    require(json_object_is_type(expected, json_type_array) && json_object_array_length(expected) == referenceCount,
            "self_test length");
    require(values.size() == valueCount, "probe shape");
    for (size_t i = 0; i < referenceCount; ++i) {
        json_object *entry = json_object_array_get_idx(expected, i);
        require(json_object_is_type(entry, json_type_double), "self_test reference type");
        const auto reference = json_object_get_double(entry);
        require(std::isfinite(reference), "self_test reference");
        require(std::isfinite(values[i]), "probe output");
        require(std::abs(reference - values[i]) <= tolerance, "probe output");
    }
}

void verifyNorm(json_object *expected, double measured, double tolerance) {
    require(json_object_is_type(expected, json_type_double), "self_test norm type");
    const double reference = json_object_get_double(expected);
    require(std::isfinite(reference) && reference > 0.0, "self_test norm");
    require(std::isfinite(measured) && measured > 0.0, "probe norm");
    require(std::abs(reference - measured) <= tolerance, "probe norm");
}

}

Package loadPackage(const std::string &directory) {
    Package result;
    const fs::path root = fs::canonical(directory);
    result.directory = root.string();
    const auto file = root / "manifest.json";
    require(fs::file_size(file) <= 65536, "manifest size");
    result.version = "v1-" + checksum(file);
    require(root.filename() == result.version, "manifest checksum");
    static constexpr char kBaseline[] =
        "v1-6b4b9b33762eab197394b082ed96062b816d48a78f7499564035aab3ba4f86c2";
    require(result.version == kBaseline || approvedVersion(result.version), "unapproved version");
    Json manifest(json_object_from_file(file.c_str()), json_object_put);
    require(manifest && json_object_is_type(manifest.get(), json_type_object), "manifest");
    auto *info = manifest.get();
    check(info, "format", "1");
    check(info, "vad", R"("off")");
    check(info, "keywords", R"(["xiaohong"])");
    check(info, "frontend", R"({"channels":1,"dither":0,"fft_size":512,"format":"S16_LE","frame_samples":400,
        "high_hz":8000,"hop_samples":160,"log_power_floor":1.1920928955078125e-07,"low_hz":20,"mel_bins":80,
        "preemphasis":0.97,"remove_dc":true,"sample_rate":16000,"snip_edges":true,"window":"povey"})");
    auto *kws = field(info, "kws");
    auto *offset = field(kws, "anchor_offset_ms");
    if (offset) {
        require(json_object_is_type(offset, json_type_int), "offset type");
        result.offsetMs = json_object_get_int64(offset);
        require(result.offsetMs >= -120 && result.offsetMs <= 300, "offset range");
        result.calibrated = true;
    }
    auto *threshold = field(kws, "threshold");
    require(threshold && json_object_is_type(threshold, json_type_double), "threshold type");
    result.threshold = json_object_get_double(threshold);
    require(std::isfinite(result.threshold) && result.threshold >= 0.10 && result.threshold <= 0.99, "threshold range");
    auto *confirm = field(kws, "confirm_ms");
    require(confirm && json_object_is_type(confirm, json_type_int), "confirm_ms type");
    result.confirmMs = json_object_get_int64(confirm);
    require(result.confirmMs >= 0 && result.confirmMs <= 500, "confirm_ms range");
    auto *dedup = field(kws, "dedup_ms");
    require(dedup && json_object_is_type(dedup, json_type_int), "dedup_ms type");
    result.dedupMs = json_object_get_int64(dedup);
    require(result.dedupMs >= 0 && result.dedupMs <= 30000, "dedup_ms range");
    json_object_object_del(kws, "anchor_offset_ms");
    json_object_object_del(kws, "threshold");
    json_object_object_del(kws, "confirm_ms");
    json_object_object_del(kws, "dedup_ms");
    check(info, "kws", R"({"anchor":"first_threshold_frame_end","cache":[48,126],
        "frames_per_call":2,"keyword":"xiaohong","output_stride_ms":10})");
    result.speaker = field(info, "speaker") != nullptr;
    if (!result.speaker)
        for (const char *name : {"campplus.bin", "campplus.param"})
            require(!fs::exists(root / name) && !fs::is_symlink(root / name), "undeclared speaker model");
    auto *hashes = field(info, "sha256");
    auto *tests = field(info, "self_test");
    auto verify = [&](const char *name, const char *digest, const char *alternate = nullptr) {
        const auto hash = checksum(root / name);
        require(hash == digest || (alternate && hash == alternate), name);
        check(hashes, name, ("\"" + hash + "\"").c_str());
    };
    auto verifyListed = [&](const char *name) {
        const auto hash = checksum(root / name);
        check(hashes, name, ("\"" + hash + "\"").c_str());
        return hash;
    };
    require(fs::file_size(root / "kws.bin") == 231312, "kws.bin size");
    result.kwsSha = verifyListed("kws.bin");
    verify("kws.param", "90286615241a44f271b4ef9663a9b1d5a702ef004179641c8b3f2a70eb3cc46d");
    Mdtc net(result.directory);
    require(net.available(), "KWS load");
    verifyNumbers(field(tests, "kws_scores"), 2, net.infer(probe(2)), 2, 1e-6);
    verifyNorm(field(tests, "kws_cache_norm"), norm(net.cache()), 0.001);
    if (result.speaker) {
        require(result.calibrated, "uncalibrated speaker boundaries");
        check(info, "speaker", R"({"model":"iic/speech_campplus_sv_zh-cn_16k-common","revision":"v1.0.0",
            "feature_version":1,"cmn":true,"dimensions":192,"normalize":"l2","min_ms":400,"max_ms":1350})");
        require(fs::file_size(root / "campplus.bin") == 27633156, "campplus.bin size");
        result.speakerSha = verifyListed("campplus.bin");
        verify("campplus.param", "11861b80ae67f1b669c1bb8423608b66228288b6c29471daf11b68ec19abae06",
               "08c8a57616d696364c48930c23d6b287151119e3042504ee466ebb9fe1c28c15");
        CampPlus speaker(result.directory);
        require(speaker.available(), "CAM++ load");
        const auto embedding = speaker.infer(probe(38));
        verifyNumbers(field(tests, "speaker_first"), 4, embedding, 192, 0.0005);
        verifyNorm(field(tests, "speaker_norm"), norm(embedding), 0.001);
    }
    return result;
}
}
