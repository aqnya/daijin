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
#include "sroot.hpp"

#include "cli.hpp"
#include "paths.hpp"
#include "ui.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <unistd.h>

namespace daijin {
namespace {

std::string executableDir() {
  std::string path = currentExePath();
  if (path.empty()) {
    return {};
  }
  size_t slash = path.find_last_of('/');
  if (slash == std::string::npos) {
    return ".";
  }
  return path.substr(0, slash);
}

std::string guestHomeDir(const std::string &containerDir) {
  std::ifstream passwd(containerDir + "/etc/passwd");
  std::string line;
  while (std::getline(passwd, line)) {
    if (line.empty() || line[0] == '#') {
      continue;
    }
    std::vector<std::string> fields;
    size_t start = 0;
    while (true) {
      size_t colon = line.find(':', start);
      fields.push_back(line.substr(
          start, colon == std::string::npos ? std::string::npos : colon - start));
      if (colon == std::string::npos) {
        break;
      }
      start = colon + 1;
    }
    if (fields.size() >= 6 && fields[2] == "0") {
      const std::string &home = fields[5];
      if (!home.empty() && home[0] == '/' && pathExists(containerDir + home)) {
        return home;
      }
      break;
    }
  }
  if (pathExists(containerDir + "/root")) {
    return "/root";
  }
  return "/";
}

std::string resolveSrootExecutable() {
  std::string resolved = resolveExecutable("sroot");
  if (!resolved.empty()) {
    return resolved;
  }
  std::string dir = executableDir();
  if (!dir.empty()) {
    std::string candidate = dir + "/sroot";
    if (pathExists(candidate)) {
      return candidate;
    }
  }
  return {};
}

} // namespace

std::vector<std::string> buildSrootCommand(const SrootOptions &options) {
  std::vector<std::string> command = {
      "sroot", "-r", options.containerDir, "-w",
      guestHomeDir(options.containerDir), "-e", "TMPDIR=/tmp"};
  for (const auto &arg : splitShellWords(options.extraArgs)) {
    command.push_back(arg);
  }
  if (options.command.empty()) {
    if (pathExists(options.containerDir + "/bin/sh")) {
      command.push_back("/bin/sh");
    }
  } else {
    command.insert(command.end(), options.command.begin(), options.command.end());
  }
  return command;
}

int launchSroot(const SrootOptions &options, bool replaceProcess) {
  std::vector<std::string> command = buildSrootCommand(options);
  std::string resolved = resolveSrootExecutable();
  if (!resolved.empty()) {
    command[0] = resolved;
  }
  std::vector<EnvironmentVariable> environment = containerEnvironment("sroot");
  for (auto &variable : environment) {
    if (variable.name == "TMPDIR") {
      variable.value = paths::tmp;
    }
  }
  std::cout << ui::kReset << std::flush;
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
    std::perror("sroot");
    return 127;
  }
  RunOptions opts;
  opts.environment = &environment;
  return run(command, opts).status;
}

} // namespace daijin
