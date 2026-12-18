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
#include "fixup.hpp"

#include "cli.hpp"
#include "fixup_script.hpp"
#include "paths.hpp"

namespace daijin {

const char *fixupScript() { return kFixupScript; }

void installFixupInContainer(const std::string &containerDir, bool asRoot) {
  std::string directory = containerDir + "/tmp";
  makeDirs(directory, asRoot);
  std::string path = directory + "/fixup.sh";
  writeTextFile(path, fixupScript(), asRoot);
  chmodPath(path, 0777, asRoot);
}

void installFixupInHostTmp() {
  makeDirs(paths::tmp, false);
  std::string path = paths::tmp + "/fixup.sh";
  writeTextFile(path, fixupScript(), false);
  chmodPath(path, 0777, false);
}

} // namespace daijin
