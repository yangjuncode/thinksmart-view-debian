// SPDX-License-Identifier: GPL-3.0-or-later
#include "keyword_store.hpp"

#include <glib.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <unistd.h>

#include "energy_gate.hpp"
#include "models.hpp"

namespace fs = std::filesystem;
using namespace wake;

namespace {

void require(bool valid, const std::string &reason) {
    if (!valid) throw std::runtime_error("keywords: " + reason);
}

std::vector<uint8_t> slurp(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    require(in.good(), "cannot read " + path.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void store(std::vector<uint8_t> &bytes, const fs::path &path) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.close();
    fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write);
}

void reseal(std::vector<uint8_t> &bytes) {
    std::unique_ptr<GChecksum, decltype(&g_checksum_free)> sum(g_checksum_new(G_CHECKSUM_SHA256), g_checksum_free);
    const size_t body = bytes.size() - 32;
    g_checksum_update(sum.get(), bytes.data(), static_cast<gssize>(body));
    gsize length = 32;
    g_checksum_get_digest(sum.get(), bytes.data() + body, &length);
}

size_t phraseBytes(const std::vector<uint8_t> &bytes) {
    const size_t overhead = 8 + 12 + 231312 + 32;
    return bytes.size() - overhead;
}

std::vector<int16_t> readPcm(const fs::path &path) {
    const auto raw = slurp(path);
    require(raw.size() % 2 == 0 && !raw.empty(), "fixture is not S16 " + path.string());
    std::vector<int16_t> samples(raw.size() / 2);
    std::memcpy(samples.data(), raw.data(), raw.size());
    return samples;
}

int countHits(const std::string &directory, const std::string &id, const std::vector<int16_t> &samples,
              std::string *keyword) {
    WakeSpotter spotter(directory, 0.65, 40, 0, false, id);
    require(spotter.available(), "cannot load " + id + ": " + spotter.lastError());
    EnergyGate gate;
    int hits = 0;
    for (size_t off = 0; off < samples.size(); off += 320) {
        const size_t count = std::min<size_t>(320, samples.size() - off);
        const GateOutput out = gate.process(static_cast<SampleIndex>(off), samples.data() + off, count);
        for (const auto &block : out.blocks) spotter.feed(block);
        for (KeywordHit hit = spotter.poll(); hit.hit; hit = spotter.poll()) {
            ++hits;
            if (keyword) *keyword = hit.keyword;
        }
    }
    return hits;
}

// 5 or 6 character variant: the real weights and probe with a different phrase, resealed.
std::vector<uint8_t> reword(const std::vector<uint8_t> &base, const char *phrase) {
    const size_t phraseLength = std::strlen(phrase);
    require(phraseLength == 12 || phraseLength == 15 || phraseLength == 18, "bad test phrase length");
    std::vector<uint8_t> bytes(8, 0);
    std::memcpy(bytes.data(), "TSWK0001", 8);
    bytes.insert(bytes.end(), phrase, phrase + phraseLength);
    const size_t probeStart = 8 + phraseBytes(base);
    bytes.insert(bytes.end(), base.begin() + probeStart, base.end() - 32);
    bytes.resize(bytes.size() + 32, 0);
    reseal(bytes);
    return bytes;
}

}  // namespace

int main(int argc, char **argv) {
    try {
        require(argc == 4, "usage: test_keywords WORD_DIR FIXTURE_DIR MODEL_DIR");
        const fs::path words = argv[1];
        const fs::path fixtures = argv[2];
        const fs::path models = argv[3];
        const auto builtinParam = slurp(models / "kws.param");

        std::string templatePath = (fs::temp_directory_path() / "wake-keywords-XXXXXX").string();
        require(mkdtemp(templatePath.data()) != nullptr, "cannot create the test directory");
        const fs::path work(templatePath);
        const std::string state = (work / "state").string();

        KeywordStore store1(state, builtinParam);
        require(store1.error().empty(), "store: " + store1.error());
        require(store1.ids().size() == 1 && store1.ids().front() == "xiaohong", "built-in id");
        require(store1.label("xiaohong") == "小红小红", "built-in label");

        const fs::path ma = words / "小马小马.tswake";
        const fs::path yang = words / "小杨小杨.tswake";
        require(fs::is_regular_file(ma) && fs::is_regular_file(yang), "missing keyword packages");
        const auto maBytes = slurp(ma);
        const auto yangBytes = slurp(yang);

        KeywordPackage importedMa;
        KeywordPackage importedYang;
        std::string error;
        require(store1.import(maBytes, importedMa, &error), "import ma: " + error);
        require(store1.import(yangBytes, importedYang, &error), "import yang: " + error);
        require(importedMa.id.rfind("kw-", 0) == 0 && importedMa.id.size() == 27, "id shape");
        require(importedMa.version.rfind("ts-", 0) == 0 && importedMa.version.size() == 67, "version shape");
        require(importedMa.label == "小马小马" && importedYang.label == "小杨小杨", "labels");
        require(importedMa.id != importedYang.id, "distinct ids");
        require(store1.ids().size() == 3, "ids after import");
        std::printf("imported %s %s\n", importedMa.id.c_str(), importedYang.id.c_str());

        KeywordPackage again;
        require(store1.import(maBytes, again, &error), "reimport: " + error);
        require(again.id == importedMa.id, "reimport keeps the id");
        require(store1.ids().size() == 3, "reimport stays idempotent");

        // 5 and 6 character phrases must be accepted by the package check.
        KeywordPackage five;
        KeywordPackage six;
        require(validateKeywordPackage(reword(maBytes, "小马小马跑"), &five, &error), "5 bytes: " + error);
        require(five.label.size() == 15, "5 character label bytes");
        require(validateKeywordPackage(reword(maBytes, "小马小马跑步"), &six, &error), "6 bytes: " + error);
        require(six.label.size() == 18, "6 character label bytes");
        std::printf("phrase lengths accepted: 12 15 18\n");

        // Non-Chinese phrases are refused.
        {
            KeywordPackage rejected;
            auto latin = maBytes;
            std::memcpy(latin.data() + 8, "abcd", 4);
            std::memcpy(latin.data() + 12, "小马", 6);
            reseal(latin);
            require(!validateKeywordPackage(latin, &rejected, &error), "latin phrase must be refused");
            auto space = maBytes;
            std::memcpy(space.data() + 8, "小马 小马", 12);
            reseal(space);
            require(!validateKeywordPackage(space, &rejected, &error), "phrase with a space must be refused");
        }
        std::printf("refused non-Chinese phrases\n");

        // The same weights under another name must be refused.
        KeywordPackage sameWeights;
        require(!store1.import(reword(maBytes, "小马小马跑"), sameWeights, &error), "same weights must be refused");
        std::printf("refused same weights: %s\n", error.c_str());

        // Broken packages are refused before anything reaches the disk.
        KeywordStore probeStore(state + "/probe", builtinParam);
        KeywordPackage ignored;
        auto broken = maBytes;
        broken[broken.size() - 1] ^= 0xFF;
        require(!probeStore.import(broken, ignored, &error), "digest must fail");
        std::printf("refused digest: %s\n", error.c_str());

        auto wrongProbe = maBytes;
        const float shifted = 0.5f;
        std::memcpy(wrongProbe.data() + 8 + phraseBytes(maBytes), &shifted, sizeof(shifted));
        reseal(wrongProbe);
        require(!probeStore.import(wrongProbe, ignored, &error), "probe must fail");
        std::printf("refused probe: %s\n", error.c_str());

        auto negativeZero = maBytes;
        std::memcpy(negativeZero.data() + 8 + phraseBytes(maBytes) + 12 + 3889 * 4, "\x00\x00\x00\x80", 4);
        reseal(negativeZero);
        require(!probeStore.import(negativeZero, ignored, &error), "negative zero tag must fail");
        std::printf("refused negative zero tag: %s\n", error.c_str());

        auto builtinWeights = maBytes;
        const auto weights = slurp(models / "kws.bin");
        std::memcpy(builtinWeights.data() + 8 + phraseBytes(maBytes) + 12, weights.data(), weights.size());
        reseal(builtinWeights);
        require(!probeStore.import(builtinWeights, ignored, &error), "built-in weights must fail");
        std::printf("refused built-in weights: %s\n", error.c_str());

        auto huge = maBytes;
        const float big = 2000.0f;
        std::memcpy(huge.data() + 8 + phraseBytes(maBytes) + 12, &big, 4);
        reseal(huge);
        require(!probeStore.import(huge, ignored, &error), "unbounded weight must fail");
        std::printf("refused unbounded weight: %s\n", error.c_str());

        require(!probeStore.import({}, ignored, &error), "empty package must fail");
        std::printf("refused empty package: %s\n", error.c_str());

        // Damaged on disk: selection and re-import must both refuse.
        KeywordStore restarted(state, builtinParam);
        restarted.rescan();
        require(restarted.usable(importedMa.id) && restarted.usable(importedYang.id), "survives restart");
        require(!restarted.usable("kw-0000000000000000000000"), "unknown id rejected");
        require(restarted.verify(importedMa.id, &error), "verify: " + error);

        const fs::path victim = fs::path(importedMa.directory) / "word.tswake";
        auto victimBytes = slurp(victim);
        victimBytes[victimBytes.size() - 1] ^= 0xFF;
        store(victimBytes, victim);
        KeywordStore damaged(state, builtinParam);
        damaged.rescan();
        require(!damaged.usable(importedMa.id), "damaged package must not be usable");
        require(!damaged.import(maBytes, ignored, &error), "damaged package must refuse re-import");
        std::printf("refused re-import over damaged package: %s\n", error.c_str());

        // Fixtures: each synthesized phrase wakes only its own word.
        const auto maPcm = readPcm(fixtures / "ma.s16");
        const auto yangPcm = readPcm(fixtures / "yang.s16");
        std::string keyword;
        require(countHits(importedYang.directory, importedYang.id, maPcm, &keyword) == 0,
                "ma fixture must not wake the yang package");
        require(countHits(importedYang.directory, importedYang.id, yangPcm, &keyword) == 1,
                "yang fixture must hit once");
        require(keyword == importedYang.id, "yang hit carries its id");
        std::printf("fixture hits: %s\n", importedYang.id.c_str());

        // The graph is always the verified built-in one, never one from the package.
        const fs::path paramPath = fs::path(importedYang.directory) / "kws.param";
        auto swapped = slurp(paramPath);
        swapped[0] ^= 0xFF;
        store(swapped, paramPath);
        KeywordStore badGraph(state, builtinParam);
        badGraph.rescan();
        require(!badGraph.usable(importedYang.id), "replaced graph must not be usable");
        require(!badGraph.verify(importedYang.id, &error), "replaced graph must not verify");

        fs::remove_all(work);
        std::printf("all keyword checks passed\n");
        return 0;
    } catch (const std::exception &ex) {
        std::fprintf(stderr, "%s\n", ex.what());
        return 1;
    }
}
