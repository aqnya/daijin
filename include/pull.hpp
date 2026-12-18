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

namespace daijin {

enum class RootfsSource {
  Docker,
  Lxc,
  Rootfstool,
};

struct PullRequest {
  RootfsSource source = RootfsSource::Docker;
  // Docker source.
  std::string image;
  std::string tag;
  // LXC and rootfstool sources.
  std::string distro;
  std::string version;
  // rootfstool source.
  std::string mirror;
  // Optional container name. A distro-version-time name is generated when empty.
  std::string name;
  // Run the rurima pull command through sudo.
  bool pullWithSudo = false;
};

struct PulledRootfs {
  std::string distro;
  std::string version;
  std::string name;
  std::string containerDir;
  // Only set by the rootfstool path.
  std::string rootfsPath;
};

// Fetches a rootfs without any interactive prompts.
PulledRootfs pullRootfs(const PullRequest &request);

} // namespace daijin
