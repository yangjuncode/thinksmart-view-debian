// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace wake {

struct KeywordEntry {
    std::string id;
    std::string label;
    std::string tokens;
};

class KeywordStore {
public:
    static constexpr const char *kDefaultId = "xiaohong";
    static constexpr const char *kDefaultLabel = "小红小红";
    static constexpr const char *kDefaultTokens = "x iǎo h óng x iǎo h óng";
    static constexpr size_t kMaxKeywords = 32;

    explicit KeywordStore(std::string path);
    ~KeywordStore() = default;
    KeywordStore(const KeywordStore &) = delete;
    KeywordStore &operator=(const KeywordStore &) = delete;

    const std::string &path() const { return path_; }
    const std::string &error() const { return error_; }

    void load();
    const std::vector<KeywordEntry> &entries() const { return entries_; }
    const KeywordEntry *find(const std::string &id) const;
    std::vector<std::string> ids() const;
    std::vector<std::pair<std::string, std::string>> labels() const;
    std::string label(const std::string &id) const;
    std::string tokens(const std::string &id) const;

    // Create (if id is empty) or update (if id exists) a wake word.
    // If rawTokens is empty, automatically converts label (Chinese) to Sherpa tokens.
    bool prepareSave(const std::string &id, const std::string &label, const std::string &rawTokens,
                     std::vector<KeywordEntry> &nextEntries, KeywordEntry &out, std::string *error) const;
    bool prepareDelete(const std::string &id, std::vector<KeywordEntry> &nextEntries, std::string *error) const;
    bool commit(std::vector<KeywordEntry> nextEntries, std::string *error);

    bool saveKeyword(const std::string &id, const std::string &label, const std::string &rawTokens,
                     KeywordEntry &out, std::string *error);
    bool deleteKeyword(const std::string &id, std::string *error);

private:
    bool persist(const std::vector<KeywordEntry> &next, std::string *error);
    static KeywordEntry defaultEntry();
    static std::string makeId(const std::string &label, const std::vector<KeywordEntry> &existing);

    std::string path_;
    std::vector<KeywordEntry> entries_;
    std::string error_;
};

}  // namespace wake
