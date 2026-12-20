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
#include "commands.hpp"

#include "cli.hpp"
#include "ui.hpp"
#include "config.hpp"
#include "paths.hpp"
#include "proot.hpp"
#include "sroot.hpp"

#include <filesystem>
#include <iostream>

namespace daijin {
namespace {

bool validContainerName(const std::string &name) {
  return !name.empty() && name.find('/') == std::string::npos && name != "." &&
         name != "..";
}

bool validBackend(const std::string &backend) {
  return backend == "proot" || backend == "sroot";
}

std::string configPathFor(const std::string &name) {
  return paths::containers + "/" + name + ".conf";
}

int removeRootlessContainer(const std::string &configPath,
                            const ContainerConfig &config,
                            const std::string &processName) {
  const std::string &directory = config.containerDir;
  if (directory.empty() || directory == "/") {
    ui::printError("Incorrect config");
    return 1;
  }
  (void)run({"killall", "-9", processName});
  (void)run({"rm", "-rf", directory});
  (void)run({"rm", configPath});
  return 0;
}

int removeProotContainer(const std::string &configPath,
                         const ContainerConfig &config) {
  return removeRootlessContainer(configPath, config, "proot");
}

int removeSrootContainer(const std::string &configPath,
                         const ContainerConfig &config) {
  return removeRootlessContainer(configPath, config, "sroot");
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
    ui::printError("Invalid container name: " + name);
    return 1;
  }
  std::string configPath = configPathFor(name);
  if (!pathExists(configPath)) {
    ui::printError("Container not found: " + name);
    return 1;
  }
  chmodPath(configPath, 0777, false);

  ContainerConfig config;
  (void)loadContainerConfig(configPath, config);

  if (config.backend == "proot") {
    ProotOptions options;
    options.containerDir = config.containerDir;
    options.extraArgs = config.extraArgs;
    return launchProot(options, true);
  }
  if (config.backend == "sroot") {
    SrootOptions options;
    options.containerDir = config.containerDir;
    options.extraArgs = config.extraArgs;
    return launchSroot(options, true);
  }
  ui::printError("Incorrect config");
  return 1;
}

int removeContainer(const std::string &name) {
  if (!validContainerName(name)) {
    ui::printError("Invalid container name: " + name);
    return 1;
  }
  std::string configPath = configPathFor(name);
  if (!pathExists(configPath)) {
    ui::printError("Container not found: " + name);
    return 1;
  }
  chmodPath(configPath, 0777, false);

  ContainerConfig config;
  (void)loadContainerConfig(configPath, config);
  if (config.backend == "proot") {
    return removeProotContainer(configPath, config);
  }
  if (config.backend == "sroot") {
    return removeSrootContainer(configPath, config);
  }
  ui::printError("Incorrect config");
  return 1;
}

int registerContainer(const std::string &name, const std::string &path,
                      const std::string &backend) {
  if (!validContainerName(name)) {
    ui::printError("Invalid container name: " + name);
    return 1;
  }
  if (!validBackend(backend)) {
    ui::printError("Invalid backend: " + backend);
    return 1;
  }

  std::error_code ec;
  std::filesystem::path canonical = std::filesystem::canonical(path, ec);
  if (ec || !std::filesystem::exists(canonical)) {
    ui::printError("Cannot find the path: " + path);
    return 1;
  }
  std::string containerDir = canonical.string();

  makeDirs(paths::containers);
  std::string configPath = configPathFor(name);
  if (pathExists(configPath)) {
    ui::printError("The name has already been taken: " + name);
    return 1;
  }

  writeTextFile(configPath, "backend=\"" + backend + "\"\ncontainer_dir=\"" +
                                containerDir + "\"\n");
  chmodPath(configPath, 0777, false);
  ui::printTheme("Registered container " + name);
  return 0;
}

int configureContainer(const std::string &name,
                       const ContainerConfigUpdate &update) {
  if (!validContainerName(name)) {
    ui::printError("Invalid container name: " + name);
    return 1;
  }
  std::string configPath = configPathFor(name);
  if (!pathExists(configPath)) {
    ui::printError("Container not found: " + name);
    return 1;
  }
  if (update.backend.has_value() && !validBackend(*update.backend)) {
    ui::printError("Invalid backend: " + *update.backend);
    return 1;
  }
  if (update.containerDir.has_value() && update.containerDir->empty()) {
    ui::printError("container_dir cannot be empty");
    return 1;
  }

  const bool hasUpdate = update.backend.has_value() ||
                         update.containerDir.has_value() ||
                         update.extraArgs.has_value();
  if (!hasUpdate) {
    ContainerConfig config;
    if (!loadContainerConfig(configPath, config)) {
      ui::printError("Failed to read config: " + configPath);
      return 1;
    }
    std::cout << "backend=\"" << config.backend << "\"\n";
    std::cout << "container_dir=\"" << config.containerDir << "\"\n";
    std::cout << "extra_args=\"" << config.extraArgs << "\"\n";
    return 0;
  }

  if (!updateContainerConfig(configPath, update)) {
    ui::printError("Failed to update config: " + configPath);
    return 1;
  }
  chmodPath(configPath, 0777, false);
  ui::printTheme("Configured container " + name);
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
    std::error_code entryEc;
    if (entry.is_directory(entryEc)) {
      // Container rootfs directories live alongside cached archives.
      continue;
    }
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
