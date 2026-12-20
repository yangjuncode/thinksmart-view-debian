// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
#include <vector>

namespace wake {

struct Config {
    bool enabled = false;
    std::string keyword = "xiaohong";
    std::string vadMode = "off";
    std::string speakerMode = "off";
    bool rejectUnknownWake = false;
    bool speakerPreload = false;
    double threshold = 0.65;
    int64_t confirmMs = 40;
    int64_t dedupMs = 2000;
    int64_t gateThresholdDbfs = -48;
    int64_t preRollMs = 160;
    int64_t holdMs = 800;
    double speakerThreshold = 0.55;
    double ambiguityGap = 0.06;
    int64_t minKeywordMs = 650;
    int64_t maxKeywordMs = 1350;
    int64_t minVoicedMs = 400;
};

enum class ConfigKey {
    Enabled, Keyword, VadMode, SpeakerMode, RejectUnknownWake, SpeakerPreload,
    Threshold, ConfirmMs, DedupMs, GateThresholdDbfs, PreRollMs, HoldMs,
    SpeakerThreshold, AmbiguityGap, MinKeywordMs, MaxKeywordMs, MinVoicedMs,
};

const std::vector<ConfigKey> &configKeys();
const char *configKeyName(ConfigKey key);
bool configKeyLookup(const std::string &name, ConfigKey &key);

std::string configValue(const Config &config, ConfigKey key);
void applyConfigValue(Config &config, ConfigKey key, const std::string &value);

Config parseConfig(const std::string &json);
std::string serializeConfig(const Config &config);

class ConfigStore {
public:
    explicit ConfigStore(std::string path);
    const std::string &path() const { return path_; }

    bool load(Config &out, std::string *error, bool *missing = nullptr) const;
    bool save(const Config &config, std::string *error) const;

private:
    std::string path_;
};

std::string defaultConfigPath();

}  // namespace wake
