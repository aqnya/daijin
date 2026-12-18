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

#include <cstdlib>
#include <filesystem>
#include <iostream>

namespace daijin {
namespace {

void showContainerList(const std::vector<std::string> &files) {
  std::cout << kTheme;
  for (size_t i = 0; i < files.size(); ++i) {
    std::cout << "[" << (i + 1) << "] " << containerDisplayName(files[i])
              << " \n";
  }
  std::cout << kReset;
}

void chmodContainerFiles() {
  for (const auto &file : listContainerFiles()) {
    chmodPath(paths::containers + "/" + file, 0777, false);
  }
}

std::string chooseContainer() {
  auto files = listContainerFiles();
  if (files.empty()) {
    printError("No container found");
    std::exit(1);
  }
  showContainerList(files);
  int number = selectRange("Choose the container: ", 1,
                           static_cast<int>(files.size()));
  return paths::containers + "/" + files[static_cast<size_t>(number - 1)];
}

int removeRuriContainer(const std::string &configPath,
                        const ContainerConfig &config) {
  const std::string &directory = config.containerDir;
  std::cout << "\n\n" << kYellow
            << "Warning: please reboot your device before removing the "
               "container.\n";
  std::cout << "I am not responsible for anything that may happen to your "
               "device by using this script !!!\n";
  std::cout << "\n\n"
            << "Press CTRL-C to cancel this script\n"
            << "Or press yes to remove this container\n";
  auto answer = promptLine("=> ");
  if (!answer || trim(*answer) != "yes") {
    std::cout << "exit\n";
    return 0;
  }
  if (directory.empty() || directory == "/") {
    return 1;
  }
  RunOptions sudoOpts;
  sudoOpts.sudo = true;
  (void)run({"rurima", "r", "-U", directory}, sudoOpts);
  std::cout << "This is the last chance to regret it\n"
            << "Press CTRL-C to cancel this script\n"
            << "Or press enter to continue\n";
  (void)promptLine("");
  (void)run({"rm", "-rvf", directory}, sudoOpts);
  (void)run({"rm", configPath}, sudoOpts);
  return 0;
}

int removeProotContainer(const std::string &configPath,
                         const ContainerConfig &config) {
  const std::string &directory = config.containerDir;
  std::cout << "\n\n" << kYellow << "Warning:\n";
  std::cout << "I am not responsible for anything that may happen to your "
               "device by using this script !!!\n";
  std::cout << "\n\n"
            << "Press CTRL-C to cancel this script\n"
            << "Or press yes to remove this container\n";
  auto answer = promptLine("=> ");
  if (!answer || trim(*answer) != "yes") {
    std::cout << "exit\n";
    return 0;
  }
  if (directory.empty() || directory == "/") {
    printError("Incorrect config");
    return 1;
  }
  (void)run({"killall", "-9", "proot"});
  std::cout << "This is the last chance to regret it\n"
            << "Press CTRL-C to cancel this script\n"
            << "Or press enter to continue\n";
  (void)promptLine("");
  (void)run({"rm", "-rf", directory});
  (void)run({"rm", configPath});
  return 0;
}

} // namespace

int runContainer() {
  chmodContainerFiles();
  std::string configPath = chooseContainer();
  ContainerConfig config;
  (void)loadContainerConfig(configPath, config);

  if (config.backend == "ruri") {
    RunOptions sudoOpts;
    sudoOpts.sudo = true;
    (void)run({"mount", "-o", "remount,suid", "/data"}, sudoOpts);
    (void)run({"rurima", "r", "-C", configPath}, sudoOpts);
    chmodPath(configPath, 0777, false);
    appendTextFile(configPath, "backend=\"ruri\"\n", false);
    std::cout << kReset << std::flush;
    RunOptions finalOpts;
    finalOpts.sudo = true;
    finalOpts.unsetLdPreload = true;
    return run({"rurima", "r", "-c", configPath}, finalOpts).status;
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

int removeContainer() {
  chmodContainerFiles();
  std::string configPath = chooseContainer();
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

int registerContainer(bool rooted) {
  makeDirs(paths::containers);

  std::cout << kTheme;
  auto input = promptLine("Enter the path of container > ");
  std::cout << kReset;
  if (!input) {
    return 1;
  }
  std::error_code ec;
  std::filesystem::path canonical =
      std::filesystem::canonical(trim(*input), ec);
  if (ec || !std::filesystem::exists(canonical)) {
    printError("Cannot find the path");
    return 1;
  }
  std::string containerDir = canonical.string();

  std::string backend = "proot";
  if (rooted) {
    std::cout << kTheme << "Choose the backend:\n" << kReset;
    auto chosen = promptLine("[1] ruri [2] proot > ");
    if (chosen && trim(*chosen) == "1") {
      backend = "ruri";
    }
  }

  auto nameInput = promptLine("Name the container > ");
  if (!nameInput) {
    return 1;
  }
  std::string name = trim(*nameInput);
  std::string configPath = paths::containers + "/" + name + ".conf";
  if (pathExists(configPath)) {
    printError("The name has already been taken");
    return 1;
  }

  if (backend == "ruri") {
    RunOptions opts;
    opts.sudo = true;
    opts.unsetLdPreload = true;
    (void)run({"ruri", "-D", "-o", configPath, containerDir}, opts);
    appendTextFile(configPath, "backend=\"ruri\"\n", true);
  } else {
    writeTextFile(configPath, "backend=\"proot\"\ncontainer_dir=\"" +
                                  containerDir + "\"\n");
  }
  for (const auto &file : listContainerFiles()) {
    chmodPath(paths::containers + "/" + file, 0777, false);
  }
  std::cout << kTheme << "Registered container " << name << "\n" << kReset;
  return 0;
}

int clearRootfs() {
  std::cout << kYellow << "\n";
  std::cout << "rootfs are downloaded to " << paths::rootfs << "/\n";
  std::cout << "\n\n";
  std::cout << "Press CTRL-C to cancel this script\n"
            << "Or press enter to remove cached rootfs\n";
  (void)promptLine("=>");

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
