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
#include "create.hpp"

#include "cli.hpp"
#include "ui.hpp"
#include "fixup.hpp"
#include "paths.hpp"
#include "proot.hpp"
#include "pull.hpp"
#include "sroot.hpp"

namespace daijin {
namespace {

bool validBackend(const std::string &backend) {
  return backend == "proot" || backend == "sroot";
}

void setupProotContainer(const PulledRootfs &pulled) {
  installFixupInContainer(pulled.containerDir, false);
  installFixupInHostTmp();

  ProotOptions options;
  options.containerDir = pulled.containerDir;
  options.command = {"/tmp/fixup.sh"};
  (void)launchProot(options, false);

  writeTextFile(paths::containers + "/" + pulled.name + ".conf",
                "backend=\"proot\"\ncontainer_dir=\"" + pulled.containerDir +
                    "\"\n");
}

void setupSrootContainer(const PulledRootfs &pulled) {
  installFixupInContainer(pulled.containerDir, false);

  SrootOptions options;
  options.containerDir = pulled.containerDir;
  options.command = {"/tmp/fixup.sh"};
  (void)launchSroot(options, false);

  writeTextFile(paths::containers + "/" + pulled.name + ".conf",
                "backend=\"sroot\"\ncontainer_dir=\"" + pulled.containerDir +
                    "\"\n");
}

} // namespace

int createContainer(const CreateRequest &request) {
  if (!validBackend(request.backend)) {
    ui::printError("Invalid backend: " + request.backend);
    return 1;
  }

  makeDirs(paths::containers);

  PullRequest pullRequest = request.rootfs;
  PulledRootfs pulled = pullRootfs(pullRequest);

  if (request.backend == "sroot") {
    setupSrootContainer(pulled);
  } else {
    setupProotContainer(pulled);
  }
  return 0;
}

} // namespace daijin
