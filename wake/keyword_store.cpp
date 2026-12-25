// SPDX-License-Identifier: GPL-3.0-or-later
#include "keyword_store.hpp"

#include "pinyin.hpp"

#include <fcntl.h>
#include <glib.h>
#include <json-c/json.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <memory>

namespace wake {
namespace {
namespace fs = std::filesystem;
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;

std::string trim(const std::string &s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n'))
        ++start;
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n'))
        --end;
    return s.substr(start, end - start);
}

bool validId(const std::string &id) {
    if (id.empty() || id.size() > 64) return false;
    for (unsigned char c : id) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return false;
    }
    return true;
}

bool validLabel(const std::string &label, std::string *error) {
    if (label.empty()) {
        if (error) *error = "wake word name must not be empty";
        return false;
    }
    if (label.size() > 64) {
        if (error) *error = "wake word name is too long";
        return false;
    }
    if (!g_utf8_validate(label.c_str(), static_cast<gssize>(label.size()), nullptr)) {
        if (error) *error = "wake word name must be valid UTF-8";
        return false;
    }
    for (unsigned char c : label) {
        if (c < 0x20 || c == 0x7f) {
            if (error) *error = "wake word name contains control characters";
            return false;
        }
    }
    return true;
}

bool writeAtomic(const std::string &path, const std::string &content, std::string *error) {
    const fs::path target(path);
    const fs::path parent = target.parent_path();
    std::error_code ec;
    if (!parent.empty()) {
        fs::create_directories(parent, ec);
        if (ec) {
            if (error) *error = "cannot create keyword directory: " + ec.message();
            return false;
        }
        ::chmod(parent.c_str(), 0700);
    }
    const std::string tmp = path + ".tmp." + std::to_string(::getpid());
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (error) *error = std::string("cannot write keyword store: ") + std::strerror(errno);
        return false;
    }
    size_t written = 0;
    while (written < content.size()) {
        const ssize_t n = ::write(fd, content.data() + written, content.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            const int saved = errno;
            ::close(fd);
            ::unlink(tmp.c_str());
            if (error) *error = std::string("cannot write keyword store: ") + std::strerror(saved);
            return false;
        }
        written += static_cast<size_t>(n);
    }
    if (::fsync(fd) != 0 || ::close(fd) != 0) {
        const int saved = errno;
        ::unlink(tmp.c_str());
        if (error) *error = std::string("cannot flush keyword store: ") + std::strerror(saved);
        return false;
    }
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        const int saved = errno;
        ::unlink(tmp.c_str());
        if (error) *error = std::string("cannot replace keyword store: ") + std::strerror(saved);
        return false;
    }
    return true;
}

}  // namespace

KeywordStore::KeywordStore(std::string path) : path_(std::move(path)) { load(); }

KeywordEntry KeywordStore::defaultEntry() {
    return {kDefaultId, kDefaultLabel, kDefaultTokens};
}

std::string KeywordStore::makeId(const std::string &label, const std::vector<KeywordEntry> &existing) {
    for (int salt = 0; salt < 1000; ++salt) {
        const std::string seed = salt == 0 ? label : (label + "#" + std::to_string(salt));
        gchar *sum = g_compute_checksum_for_string(G_CHECKSUM_SHA256, seed.c_str(), static_cast<gssize>(seed.size()));
        std::string candidate = "kw-" + std::string(sum, 12);
        g_free(sum);
        const bool clash = std::any_of(existing.begin(), existing.end(),
                                       [&](const KeywordEntry &e) { return e.id == candidate; });
        if (!clash) return candidate;
    }
    return "kw-custom";
}

void KeywordStore::load() {
    entries_.clear();
    error_.clear();

    struct stat st{};
    if (::stat(path_.c_str(), &st) != 0) {
        entries_.push_back(defaultEntry());
        return;
    }
    if (!S_ISREG(st.st_mode) || st.st_size > 256 * 1024) {
        error_ = "invalid keywords.json file";
        entries_.push_back(defaultEntry());
        return;
    }

    Json root(json_object_from_file(path_.c_str()), json_object_put);
    if (!root || !json_object_is_type(root.get(), json_type_object)) {
        error_ = "cannot parse keywords.json";
        entries_.push_back(defaultEntry());
        return;
    }
    json_object *list = nullptr;
    if (!json_object_object_get_ex(root.get(), "keywords", &list) || !json_object_is_type(list, json_type_array)) {
        error_ = "keywords.json missing keywords array";
        entries_.push_back(defaultEntry());
        return;
    }

    const size_t count = json_object_array_length(list);
    for (size_t i = 0; i < count && entries_.size() < kMaxKeywords; ++i) {
        json_object *item = json_object_array_get_idx(list, i);
        if (!item || !json_object_is_type(item, json_type_object)) continue;
        json_object *jid = nullptr, *jlabel = nullptr, *jtokens = nullptr;
        if (!json_object_object_get_ex(item, "id", &jid) || !json_object_is_type(jid, json_type_string)) continue;
        if (!json_object_object_get_ex(item, "label", &jlabel) || !json_object_is_type(jlabel, json_type_string))
            continue;
        if (!json_object_object_get_ex(item, "tokens", &jtokens) || !json_object_is_type(jtokens, json_type_string))
            continue;
        const std::string id = trim(json_object_get_string(jid));
        const std::string lbl = trim(json_object_get_string(jlabel));
        const std::string rawTok = trim(json_object_get_string(jtokens));
        std::string normTok;
        if (!validId(id) || !validLabel(lbl, nullptr) || !normalizeSherpaTokens(rawTok, normTok, nullptr)) continue;
        if (find(id)) continue;
        entries_.push_back({id, lbl, normTok});
    }

    if (entries_.empty()) entries_.push_back(defaultEntry());
}

const KeywordEntry *KeywordStore::find(const std::string &id) const {
    for (const auto &entry : entries_)
        if (entry.id == id) return &entry;
    return nullptr;
}

std::vector<std::string> KeywordStore::ids() const {
    std::vector<std::string> out;
    out.reserve(entries_.size());
    for (const auto &entry : entries_) out.push_back(entry.id);
    return out;
}

std::vector<std::pair<std::string, std::string>> KeywordStore::labels() const {
    std::vector<std::pair<std::string, std::string>> out;
    out.reserve(entries_.size());
    for (const auto &entry : entries_) out.emplace_back(entry.id, entry.label);
    return out;
}

std::string KeywordStore::label(const std::string &id) const {
    if (const auto *entry = find(id)) return entry->label;
    return id;
}

std::string KeywordStore::tokens(const std::string &id) const {
    if (const auto *entry = find(id)) return entry->tokens;
    return {};
}

bool KeywordStore::persist(const std::vector<KeywordEntry> &next, std::string *error) {
    Json root(json_object_new_object(), json_object_put);
    json_object *arr = json_object_new_array();
    for (const auto &entry : next) {
        json_object *obj = json_object_new_object();
        json_object_object_add(obj, "id", json_object_new_string(entry.id.c_str()));
        json_object_object_add(obj, "label", json_object_new_string(entry.label.c_str()));
        json_object_object_add(obj, "tokens", json_object_new_string(entry.tokens.c_str()));
        json_object_array_add(arr, obj);
    }
    json_object_object_add(root.get(), "version", json_object_new_int(1));
    json_object_object_add(root.get(), "keywords", arr);
    const char *serialized = json_object_to_json_string_ext(root.get(), JSON_C_TO_STRING_PRETTY);
    if (!serialized) {
        if (error) *error = "cannot serialize keywords.json";
        return false;
    }
    std::string content(serialized);
    content.push_back('\n');
    return writeAtomic(path_, content, error);
}

bool KeywordStore::prepareSave(const std::string &id, const std::string &rawLabel, const std::string &rawTokens,
                               std::vector<KeywordEntry> &nextEntries, KeywordEntry &out, std::string *error) const {
    const std::string cleanId = trim(id);
    const std::string cleanLabel = trim(rawLabel);
    const std::string cleanTokens = trim(rawTokens);

    if (!validLabel(cleanLabel, error)) return false;

    std::string normTokens;
    if (cleanTokens.empty()) {
        if (!chineseToSherpaTokens(cleanLabel, normTokens, error)) return false;
    } else {
        if (!normalizeSherpaTokens(cleanTokens, normTokens, error)) return false;
    }

    auto next = entries_;
    if (!cleanId.empty()) {
        if (!validId(cleanId)) {
            if (error) *error = "invalid wake word id";
            return false;
        }
        auto it = std::find_if(next.begin(), next.end(), [&](const KeywordEntry &e) { return e.id == cleanId; });
        if (it == next.end()) {
            if (error) *error = "unknown wake word id: " + cleanId;
            return false;
        }
        it->label = cleanLabel;
        it->tokens = normTokens;
        out = *it;
    } else {
        if (next.size() >= kMaxKeywords) {
            if (error) *error = "maximum number of wake words reached";
            return false;
        }
        const std::string newId = makeId(cleanLabel, next);
        out = {newId, cleanLabel, normTokens};
        next.push_back(out);
    }

    nextEntries = std::move(next);
    return true;
}

bool KeywordStore::prepareDelete(const std::string &id, std::vector<KeywordEntry> &nextEntries,
                                 std::string *error) const {
    const std::string cleanId = trim(id);
    if (entries_.size() <= 1) {
        if (error) *error = "at least one wake word must remain";
        return false;
    }
    auto next = entries_;
    auto it = std::find_if(next.begin(), next.end(), [&](const KeywordEntry &e) { return e.id == cleanId; });
    if (it == next.end()) {
        if (error) *error = "unknown wake word id: " + cleanId;
        return false;
    }
    next.erase(it);
    nextEntries = std::move(next);
    return true;
}

bool KeywordStore::commit(std::vector<KeywordEntry> nextEntries, std::string *error) {
    if (!persist(nextEntries, error)) return false;
    entries_ = std::move(nextEntries);
    error_.clear();
    return true;
}

bool KeywordStore::saveKeyword(const std::string &id, const std::string &rawLabel, const std::string &rawTokens,
                               KeywordEntry &out, std::string *error) {
    std::vector<KeywordEntry> next;
    if (!prepareSave(id, rawLabel, rawTokens, next, out, error)) return false;
    return commit(std::move(next), error);
}

bool KeywordStore::deleteKeyword(const std::string &id, std::string *error) {
    std::vector<KeywordEntry> next;
    if (!prepareDelete(id, next, error)) return false;
    return commit(std::move(next), error);
}

}  // namespace wake
