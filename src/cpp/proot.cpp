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

#include <cstdio>
#include <cstdlib>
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

std::string prootExecutable() {
  const std::string bundled = paths::prefix + "/bin/daijin-proot";
  if (access(bundled.c_str(), X_OK) == 0) {
    return bundled;
  }
  return "proot";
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
  std::vector<std::string> command = buildProotCommand(options);
  // Resolve the proot binary with the host environment before replacing the
  // process environment with the container environment.
  if (command[0].find('/') == std::string::npos) {
    std::string resolved = resolveExecutable(command[0]);
    if (!resolved.empty()) {
      command[0] = resolved;
    }
  }
  std::vector<EnvironmentVariable> environment =
      containerEnvironment("proot");
  std::cout << kReset << std::flush;
  if (replaceProcess) {
    applyEnvironment(environment);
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
  opts.environment = &environment;
  return run(command, opts).status;
}

} // namespace daijin
