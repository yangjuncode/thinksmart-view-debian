// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <gio/gio.h>

#include <string>
#include <utility>
#include <vector>

#include "config.hpp"
#include "package.hpp"

namespace wake {

GVariant *settings(const Config &config);
Config patchedConfig(const Config &base, GVariant *patch, bool speakerAvailable, bool enrolled,
                     const std::vector<std::string> &keywords = {"xiaohong"});
GVariant *capabilities(const Package &package, const std::vector<std::string> &keywords = {"xiaohong"},
                       const std::vector<std::pair<std::string, std::string>> &labels = {},
                       bool canImport = false);

}  // namespace wake
