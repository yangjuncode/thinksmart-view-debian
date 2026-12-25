// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdio>
#include <filesystem>
#include <string>
#include <unistd.h>

#include "keyword_store.hpp"
#include "pinyin.hpp"

namespace {

int failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);        \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

void testPinyin() {
    std::string out, err;
    CHECK(wake::chineseToSherpaTokens("小红小红", out, &err));
    CHECK(out == "x iǎo h óng x iǎo h óng");
    CHECK(wake::chineseToSherpaTokens("小爱同学", out, &err));
    CHECK(out == "x iǎo ài t óng x ué");
    CHECK(wake::chineseToSherpaTokens("你好小智", out, &err));
    CHECK(out == "n ǐ h ǎo x iǎo zh ì");
    CHECK(wake::normalizeSherpaTokens("xiao3 hong2 xiao3 hong2", out, &err));
    CHECK(out == "x iǎo h óng x iǎo h óng");
    CHECK(wake::normalizeSherpaTokens("x iǎo h óng", out, &err));
    CHECK(out == "x iǎo h óng");
    CHECK(wake::normalizeSherpaTokens("yin1 yue4", out, &err));
    CHECK(out == "y īn y uè");
    CHECK(!wake::normalizeSherpaTokens("hello world", out, &err));
    CHECK(!err.empty());
}

void testStore() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("wake-kw-test-" + std::to_string(getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path file = dir / "keywords.json";

    {
        wake::KeywordStore store(file.string());
        store.load();
        CHECK(store.error().empty());
        CHECK(store.entries().size() == 1);
        CHECK(store.entries()[0].id == wake::KeywordStore::kDefaultId);
        CHECK(store.entries()[0].label == wake::KeywordStore::kDefaultLabel);
        CHECK(store.tokens(wake::KeywordStore::kDefaultId) == wake::KeywordStore::kDefaultTokens);

        wake::KeywordEntry added;
        std::string err;
        CHECK(store.saveKeyword("", "你好小智", "", added, &err));
        CHECK(!added.id.empty());
        CHECK(added.label == "你好小智");
        CHECK(added.tokens == "n ǐ h ǎo x iǎo zh ì");
        CHECK(store.entries().size() == 2);

        wake::KeywordEntry updated;
        CHECK(store.saveKeyword(added.id, "你好小智", "ni3 hao3 xiao3 zhi4", updated, &err));
        CHECK(updated.id == added.id);
        CHECK(updated.tokens == "n ǐ h ǎo x iǎo zh ì");

        CHECK(store.deleteKeyword(added.id, &err));
        CHECK(store.entries().size() == 1);
        CHECK(!store.deleteKeyword(wake::KeywordStore::kDefaultId, &err));
        CHECK(!err.empty());
    }

    // Reload from disk and verify persistence
    {
        wake::KeywordStore store(file.string());
        store.load();
        CHECK(store.error().empty());
        CHECK(store.entries().size() == 1);
        CHECK(store.entries()[0].id == wake::KeywordStore::kDefaultId);
    }

    fs::remove_all(dir);
}

}  // namespace

int main() {
    testPinyin();
    testStore();
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("all keyword & pinyin checks passed\n");
    return 0;
}
