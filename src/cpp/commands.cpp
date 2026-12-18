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
#include "commands.hpp"

#include "cli.hpp"
#include "config.hpp"
#include "paths.hpp"
#include "proot.hpp"

#include <filesystem>
#include <iostream>

namespace daijin {
namespace {

bool validContainerName(const std::string &name) {
  return !name.empty() && name.find('/') == std::string::npos && name != "." &&
         name != "..";
}

bool validBackend(const std::string &backend) {
  return backend == "ruri" || backend == "proot";
}

std::string configPathFor(const std::string &name) {
  return paths::containers + "/" + name + ".conf";
}

std::vector<std::string> ruriRunCommand(const std::string &configPath) {
  std::vector<std::string> command = {"rurima", "r", "-c", configPath};
  for (const auto &variable : containerEnvironment("ruri")) {
    command.push_back("-e");
    command.push_back(variable.name);
    command.push_back(variable.value);
  }
  return command;
}

int removeRuriContainer(const std::string &configPath,
                        const ContainerConfig &config) {
  const std::string &directory = config.containerDir;
  if (directory.empty() || directory == "/") {
    printError("Incorrect config");
    return 1;
  }
  RunOptions sudoOpts;
  sudoOpts.sudo = true;
  (void)run({"rurima", "r", "-U", directory}, sudoOpts);
  (void)run({"rm", "-rvf", directory}, sudoOpts);
  (void)run({"rm", configPath}, sudoOpts);
  return 0;
}

int removeProotContainer(const std::string &configPath,
                         const ContainerConfig &config) {
  const std::string &directory = config.containerDir;
  if (directory.empty() || directory == "/") {
    printError("Incorrect config");
    return 1;
  }
  (void)run({"killall", "-9", "proot"});
  (void)run({"rm", "-rf", directory});
  (void)run({"rm", configPath});
  return 0;
}

} // namespace

int listContainers() {
  for (const auto &file : listContainerFiles()) {
    std::cout << containerDisplayName(file) << "\n";
  }
  return 0;
}

int runContainer(const std::string &name) {
  if (!validContainerName(name)) {
    printError("Invalid container name: " + name);
    return 1;
  }
  std::string configPath = configPathFor(name);
  if (!pathExists(configPath)) {
    printError("Container not found: " + name);
    return 1;
  }
  chmodPath(configPath, 0777, false);

  ContainerConfig config;
  (void)loadContainerConfig(configPath, config);

  if (config.backend == "ruri") {
    RunOptions sudoOpts;
    sudoOpts.sudo = true;
    (void)run({"mount", "-o", "remount,suid", "/data"}, sudoOpts);
    (void)run({"rurima", "r", "-C", configPath}, sudoOpts);
    chmodPath(configPath, 0777, true);
    appendTextFile(configPath, "backend=\"ruri\"\n", false);
    std::cout << kReset << std::flush;
    RunOptions finalOpts;
    finalOpts.sudo = true;
    finalOpts.unsetLdPreload = true;
    return run(ruriRunCommand(configPath), finalOpts).status;
  }
  if (config.backend == "proot") {
    ProotOptions options;
    options.containerDir = config.containerDir;
    options.extraArgs = config.extraArgs;
    return launchProot(options, true);
  }
  printError("Incorrect config");
  return 1;
}

int removeContainer(const std::string &name) {
  if (!validContainerName(name)) {
    printError("Invalid container name: " + name);
    return 1;
  }
  std::string configPath = configPathFor(name);
  if (!pathExists(configPath)) {
    printError("Container not found: " + name);
    return 1;
  }
  chmodPath(configPath, 0777, false);

  ContainerConfig config;
  (void)loadContainerConfig(configPath, config);
  if (config.backend == "ruri") {
    return removeRuriContainer(configPath, config);
  }
  if (config.backend == "proot") {
    return removeProotContainer(configPath, config);
  }
  printError("Incorrect config");
  return 1;
}

int registerContainer(const std::string &name, const std::string &path,
                      const std::string &backend) {
  if (!validContainerName(name)) {
    printError("Invalid container name: " + name);
    return 1;
  }
  if (!validBackend(backend)) {
    printError("Invalid backend: " + backend);
    return 1;
  }

  std::error_code ec;
  std::filesystem::path canonical = std::filesystem::canonical(path, ec);
  if (ec || !std::filesystem::exists(canonical)) {
    printError("Cannot find the path: " + path);
    return 1;
  }
  std::string containerDir = canonical.string();

  makeDirs(paths::containers);
  std::string configPath = configPathFor(name);
  if (pathExists(configPath)) {
    printError("The name has already been taken: " + name);
    return 1;
  }

  if (backend == "ruri") {
    RunOptions opts;
    opts.sudo = true;
    opts.unsetLdPreload = true;
    auto result = run({"ruri", "-D", "-o", configPath, containerDir}, opts);
    if (result.status != 0) {
      printError("Failed to register the ruri container");
      return 1;
    }
    appendTextFile(configPath, "backend=\"ruri\"\n", true);
    chmodPath(configPath, 0777, true);
  } else {
    writeTextFile(configPath, "backend=\"proot\"\ncontainer_dir=\"" +
                                  containerDir + "\"\n");
    chmodPath(configPath, 0777, false);
  }
  printTheme("Registered container " + name);
  return 0;
}

int clearRootfs() {
  std::error_code ec;
  std::filesystem::directory_iterator it(paths::rootfs, ec);
  if (ec) {
    return 0;
  }
  std::vector<std::filesystem::path> entries;
  for (const auto &entry : it) {
    entries.push_back(entry.path());
  }
  RunOptions sudoOpts;
  sudoOpts.sudo = true;
  for (const auto &entry : entries) {
    (void)run({"rm", "-rf", entry.string()}, sudoOpts);
  }
  for (const auto &entry : entries) {
    std::error_code removeEc;
    std::filesystem::remove_all(entry, removeEc);
  }
  return 0;
}

} // namespace daijin
