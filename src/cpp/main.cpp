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
#include "cli.hpp"
#include "commands.hpp"
#include "create.hpp"
#include "paths.hpp"
#include "proot.hpp"

#include <iostream>
#include <unistd.h>

namespace {

void printHelp() {
  std::cout
      << "Daijin v" DAIJIN_VERSION "\n"
      << "Usage: daijin [command]\n"
      << "\n"
      << "Without a command, daijin opens the interactive menu.\n"
      << "\n"
      << "Commands:\n"
      << "  proot -r <dir> [-e \"extra args\"] [COMMAND...]\n"
      << "        Run a proot container (replaces proot_start.sh).\n"
      << "  --help     Show this help.\n"
      << "  --version  Show the version.\n";
}

bool detectRooted() {
  if (!daijin::commandExists("su")) {
    return false;
  }
  daijin::RunOptions opts;
  opts.capture = true;
  return daijin::run({"su", "-c", "true"}, opts).status == 0;
}

} // namespace

int main(int argc, char **argv) {
  if (argc > 1) {
    std::string command = argv[1];
    if (command == "--help" || command == "-h") {
      printHelp();
      return 0;
    }
    if (command == "--version") {
      std::cout << daijin::kTheme << "Daijin v" DAIJIN_VERSION
                << daijin::kReset << "\n";
      return 0;
    }
    if (command == "proot") {
      return daijin::prootCli(argc - 2, argv + 2);
    }
    if (command == "__create-rurima-ruri") {
      return daijin::createRurimaWithBackend("ruri");
    }
    std::cerr << "Unknown command: " << command << "\n";
    printHelp();
    return 1;
  }

  daijin::makeDirs(daijin::paths::etc);
  daijin::makeDirs(daijin::paths::var);

  bool rooted = detectRooted();
  if (rooted) {
    daijin::RunOptions opts;
    opts.sudo = true;
    (void)daijin::run({"chmod", "777", daijin::paths::containers}, opts);
  }

  if (isatty(STDOUT_FILENO)) {
    (void)daijin::run({"clear"});
  }
  std::cout << daijin::kTheme << "Daijin v" DAIJIN_VERSION << daijin::kReset
            << "\n";
  std::cout << daijin::kTheme
            << "[1] install\n[2] run\n[3] remove\n[4] register\n"
               "[5] clean rootfs\n[6] exit"
            << daijin::kReset << "\n";

  int todo = daijin::selectRange("choose the action: ", 1, 6);
  switch (todo) {
  case 1: {
    std::cout << daijin::kTheme << "[1] rurima\n[2] rootfstool"
              << daijin::kReset << "\n";
    int tool = daijin::selectRange("choose the way to get rootfs: ", 1, 2);
    if (tool == 2) {
      return daijin::createWithRootfstool(rooted);
    }
    return daijin::createWithRurima(rooted);
  }
  case 2:
    return daijin::runContainer();
  case 3:
    return daijin::removeContainer();
  case 4:
    return daijin::registerContainer(rooted);
  case 5:
    return daijin::clearRootfs();
  case 6:
    return 0;
  default:
    return 0;
  }
}
