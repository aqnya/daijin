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

#include <string>
#include <vector>

namespace daijin {

struct SrootOptions {
  std::string containerDir;
  // Whitespace separated extra arguments passed to sroot.
  std::string extraArgs;
  // Command and arguments executed inside the container. Empty uses the root
  // account login shell from /etc/passwd (falling back to /bin/sh).
  std::vector<std::string> command;
};

std::vector<std::string> buildSrootCommand(const SrootOptions &options);

// Launches sroot. When replaceProcess is true the current process is replaced
// with sroot (used for interactive containers); otherwise it waits.
int launchSroot(const SrootOptions &options, bool replaceProcess);

} // namespace daijin
