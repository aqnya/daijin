// Copyright 2024 moe-hacker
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

#include <string>
#include <vector>

namespace daijin {

struct ContainerConfig {
  std::string backend;
  std::string containerDir;
  std::string extraArgs;
};

// Parses the shell-like key=value config files written by rurima/ruri or by
// daijin itself. Unknown keys are ignored.
bool loadContainerConfig(const std::string &path, ContainerConfig &config);

// Returns the file names in the containers directory, sorted like `ls`.
std::vector<std::string> listContainerFiles();

std::string containerDisplayName(const std::string &fileName);

} // namespace daijin
