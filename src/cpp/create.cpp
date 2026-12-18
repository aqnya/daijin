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
#include "create.hpp"

#include "cli.hpp"
#include "fixup.hpp"
#include "paths.hpp"
#include "proot.hpp"
#include "pull.hpp"

namespace daijin {
namespace {

bool validBackend(const std::string &backend) {
  return backend == "ruri" || backend == "proot";
}

void writeRuriConfig(const std::string &configPath,
                     const PulledRootfs &pulled, bool useSudo) {
  RunOptions opts;
  opts.sudo = useSudo;
  opts.unsetLdPreload = true;
  (void)run({"rurima", "r", "-D", "-o", configPath, pulled.containerDir}, opts);
  chmodPath(configPath, 0777, useSudo);
  appendTextFile(configPath, "backend=\"ruri\"\n", useSudo);
}

void setupRuriContainer(const PulledRootfs &pulled, bool useSudo) {
  makeDirs(paths::containers, useSudo);
  installFixupInContainer(pulled.containerDir, useSudo);

  RunOptions opts;
  opts.sudo = useSudo;
  opts.unsetLdPreload = true;
  (void)run({"rurima", "r", pulled.containerDir, "/bin/sh", "/tmp/fixup.sh"},
            opts);
  writeRuriConfig(paths::containers + "/" + pulled.name + ".conf", pulled,
                  useSudo);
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

} // namespace

int createContainer(const CreateRequest &request) {
  if (!validBackend(request.backend)) {
    printError("Invalid backend: " + request.backend);
    return 1;
  }

  bool useSudo = request.backend == "ruri";
  makeDirs(paths::containers, useSudo);

  PullRequest pullRequest = request.rootfs;
  if (useSudo && pullRequest.source != RootfsSource::Rootfstool) {
    pullRequest.pullWithSudo = true;
  }
  PulledRootfs pulled = pullRootfs(pullRequest);

  if (pullRequest.source == RootfsSource::Rootfstool) {
    makeDirs(pulled.containerDir, useSudo);
    RunOptions extractOpts;
    extractOpts.sudo = useSudo;
    auto extract = run({"tar", "-xJf", pulled.rootfsPath, "-C",
                        pulled.containerDir},
                       extractOpts);
    if (extract.status != 0) {
      printError("Failed to extract rootfs");
      return 1;
    }
  }

  if (useSudo) {
    setupRuriContainer(pulled, true);
  } else {
    setupProotContainer(pulled);
  }
  return 0;
}

} // namespace daijin
