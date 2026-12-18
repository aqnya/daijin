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

struct ProotOptions {
  std::string containerDir;
  // Whitespace separated extra arguments, as in the old extra_args config.
  std::string extraArgs;
  // Command and arguments executed inside the container. Empty means run su/sh.
  std::vector<std::string> command;
};

std::vector<std::string> buildProotCommand(const ProotOptions &options);

// Launches proot. When replaceProcess is true the current process is replaced
// with proot (used for interactive containers); otherwise it waits.
int launchProot(const ProotOptions &options, bool replaceProcess);

// Implements `daijin proot ...`, the replacement for proot_start.sh.
int prootCli(int argc, char **argv);

} // namespace daijin
