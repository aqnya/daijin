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
#include "proot.hpp"

#include "cli.hpp"
#include "paths.hpp"
#include "proot_binary.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <unistd.h>

namespace daijin {
namespace {

const char *const kProcFiles[] = {
    "buddyinfo", "cgroups",     "consoles",   "crypto",    "devices",
    "diskstats", "execdomains", "fb",         "filesystems", "interrupts",
    "iomem",     "ioports",     "kallsyms",   "key-users", "keys",
    "kpageflags", "loadavg",    "locks",      "misc",      "modules",
    "pagetypeinfo", "partitions", "sched_debug", "softirqs", "stat",
    "timer_list", "uptime",     "version",    "vmallocinfo", "vmstat",
    "zoneinfo",
};

bool extractEmbeddedProot(std::string &path) {
  if (kProotBinarySize == 0) {
    return false;
  }
  std::string directory = paths::prefix + "/libexec/daijin";
  path = directory + "/proot";
  makeDirs(directory, false);

  std::string temporary =
      path + "." + std::to_string(static_cast<long>(getpid())) + ".tmp";
  std::string data(reinterpret_cast<const char *>(kProotBinary),
                   kProotBinarySize);
  writeTextFile(temporary, data, false);

  std::error_code ec;
  auto size = std::filesystem::file_size(temporary, ec);
  if (ec || size != kProotBinarySize) {
    std::filesystem::remove(temporary, ec);
    return false;
  }
  chmodPath(temporary, 0700, false);
  std::filesystem::rename(temporary, path, ec);
  if (ec) {
    std::filesystem::remove(temporary, ec);
    return false;
  }
  return true;
}

std::string prootExecutable() {
  std::string embedded;
  if (extractEmbeddedProot(embedded)) {
    return embedded;
  }

  const std::string bundled = paths::prefix + "/bin/daijin-proot";
  if (access(bundled.c_str(), X_OK) == 0) {
    return bundled;
  }
  if (kProotBinarySize > 0) {
    printError("Failed to extract the embedded proot binary");
  }
  return "proot";
}

void printUsage() {
  std::cout << kRed
            << "Unknown option, usage:\n"
            << "daijin proot <-r [container_dir]> [-e \"extra args\"] "
               "[COMMAND...ARGS...]"
            << kReset << "\n";
}

} // namespace

std::vector<std::string> buildProotCommand(const ProotOptions &options) {
  std::vector<std::string> command = {
      prootExecutable(), "--link2symlink", "--kill-on-exit", "--sysvipc", "-L",
      "--ashmem-memfd", "-0", "-r", options.containerDir,
      "-b", "/dev", "-b", "/sys", "-b", "/proc", "-w", "/root",
  };
  for (const char *file : kProcFiles) {
    command.push_back("--mount=" + paths::share + "/proc/" + file +
                      ":/proc/" + file);
  }
  command.push_back("--mount=" + paths::tmp + ":/tmp");
  command.push_back("--mount=" + options.containerDir + ":/");

  for (const auto &arg : splitShellWords(options.extraArgs)) {
    command.push_back(arg);
  }

  if (options.command.empty()) {
    if (pathExists(options.containerDir + "/bin/su")) {
      command.push_back("/bin/su");
      command.push_back("-");
      command.push_back("root");
    } else {
      command.push_back("/bin/sh");
    }
  } else {
    command.insert(command.end(), options.command.begin(), options.command.end());
  }
  return command;
}

int launchProot(const ProotOptions &options, bool replaceProcess) {
  std::error_code ec;
  std::filesystem::create_directories(paths::tmp, ec);
  setenv("PROOT_TMP_DIR", paths::tmp.c_str(), 0);

  std::vector<std::string> command = buildProotCommand(options);
  std::cout << kReset << std::flush;
  if (replaceProcess) {
    std::vector<char *> raw;
    raw.reserve(command.size() + 1);
    for (auto &arg : command) {
      raw.push_back(const_cast<char *>(arg.c_str()));
    }
    raw.push_back(nullptr);
    unsetenv("LD_PRELOAD");
    execvp(raw[0], raw.data());
    std::perror("proot");
    return 127;
  }
  RunOptions opts;
  opts.unsetLdPreload = true;
  return run(command, opts).status;
}

int prootCli(int argc, char **argv) {
  ProotOptions options;
  bool haveContainer = false;
  for (int i = 0; i < argc;) {
    std::string arg = argv[i];
    if (arg == "--root-dir" || arg == "-r") {
      if (i + 1 >= argc) {
        printUsage();
        return 1;
      }
      options.containerDir = argv[i + 1];
      haveContainer = true;
      i += 2;
    } else if (arg == "--extra-args" || arg == "-e") {
      if (i + 1 >= argc) {
        printUsage();
        return 1;
      }
      options.extraArgs = argv[i + 1];
      i += 2;
    } else {
      if (!haveContainer) {
        printUsage();
        return 1;
      }
      options.command.assign(argv + i, argv + argc);
      return launchProot(options, true);
    }
  }
  if (!haveContainer) {
    printError("container_dir is not set!");
    return 1;
  }
  return launchProot(options, true);
}

} // namespace daijin
