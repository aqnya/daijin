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

#include <iostream>
#include <unistd.h>

namespace daijin {
namespace {

std::string pickBackend(bool rooted) {
  if (!rooted) {
    return "proot";
  }
  std::cout << kTheme << "[1] ruri \n[2] proot\n" << kReset;
  int backend = selectRange("choose the backend: ", 1, 2);
  return backend == 1 ? "ruri" : "proot";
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

int createRurimaWithBackend(const std::string &backend) {
  makeDirs(paths::containers);
  PulledRootfs pulled = pullWithRurima();
  if (backend == "ruri") {
    setupRuriContainer(pulled, false);
  } else {
    setupProotContainer(pulled);
  }
  return 0;
}

int createWithRurima(bool rooted) {
  std::string backend = pickBackend(rooted);
  if (backend == "ruri" && geteuid() != 0) {
    // The original create_rurima.sh re-executed itself through sudo so that
    // rurima can write the container inside Termux's home as root.
    std::string exe = currentExePath();
    if (exe.empty()) {
      exe = "daijin";
    }
    RunOptions opts;
    opts.sudo = true;
    return run({exe, "__create-rurima-ruri"}, opts).status;
  }
  return createRurimaWithBackend(backend);
}

int createWithRootfstool(bool rooted) {
  std::string backend = pickBackend(rooted);
  PulledRootfs pulled = pullWithRootfstool();
  bool useSudo = backend == "ruri";

  makeDirs(pulled.containerDir, useSudo);
  RunOptions extractOpts;
  extractOpts.sudo = useSudo;
  (void)run({"tar", "-xJf", pulled.rootfsPath, "-C", pulled.containerDir},
            extractOpts);

  if (backend == "ruri") {
    setupRuriContainer(pulled, true);
  } else {
    setupProotContainer(pulled);
  }
  return 0;
}

} // namespace daijin
