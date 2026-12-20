// Copyright 2024 RuriOSS
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace daijin {

struct ContainerConfig {
  std::string backend;
  std::string containerDir;
  std::string extraArgs;
};

// Fields that may be changed by `daijin config`.
struct ContainerConfigUpdate {
  std::optional<std::string> backend;
  std::optional<std::string> containerDir;
  std::optional<std::string> extraArgs;
};

// Parses the shell-like key=value config files written by daijin. Unknown keys
// are ignored.
bool loadContainerConfig(const std::string &path, ContainerConfig &config);

// Updates only the specified keys in a config file, preserving all other
// lines. Returns false when the file cannot be read or written.
bool updateContainerConfig(const std::string &path,
                           const ContainerConfigUpdate &update);

// Returns the file names in the containers directory, sorted like `ls`.
std::vector<std::string> listContainerFiles();

std::string containerDisplayName(const std::string &fileName);

} // namespace daijin
