// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "models.hpp"

namespace wake {

struct KeywordPackage {
    std::string id;
    std::string version;
    std::string label;
    std::string directory;
    std::string param;
};

class KeywordStore {
public:
    static constexpr const char *kBuiltinId = "xiaohong";
    static constexpr const char *kBuiltinLabel = "小红小红";
    static constexpr size_t kMaxPackages = 32;
    static constexpr size_t kMaxBytes = 231382;

    KeywordStore(std::string directory, const std::vector<uint8_t> &builtinParam,
                 const std::string &builtinWeightSha = {});
    ~KeywordStore();
    KeywordStore(const KeywordStore &) = delete;
    KeywordStore &operator=(const KeywordStore &) = delete;

    const std::string &directory() const { return directory_; }
    const std::string &error() const { return error_; }

    void rescan();
    const std::vector<KeywordPackage> &packages() const { return packages_; }
    const KeywordPackage *find(const std::string &id) const;
    bool usable(const std::string &id) const;
    std::vector<std::string> ids() const;
    std::string label(const std::string &id) const;

    bool import(const std::vector<uint8_t> &bytes, KeywordPackage &out, std::string *error);
    bool verify(const std::string &id, std::string *error) const;

private:
    bool check(const KeywordPackage &entry, std::string *error) const;
    bool builtinWeights(const std::vector<uint8_t> &weights) const;

    std::string directory_;
    std::vector<uint8_t> builtinParam_;
    std::string builtinSha_;
    std::string builtinWeightSha_;
    std::vector<KeywordPackage> packages_;
    std::string error_;
};

bool validateKeywordPackage(const std::vector<uint8_t> &bytes, KeywordPackage *out, std::string *error,
                            std::string *word = nullptr, std::vector<uint8_t> *weights = nullptr);

}  // namespace wake
