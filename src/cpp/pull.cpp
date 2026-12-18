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
#include "pull.hpp"

#include "cli.hpp"
#include "paths.hpp"

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <iostream>

namespace daijin {
namespace {

std::vector<std::string> lines(const std::string &text) {
  std::vector<std::string> result;
  size_t start = 0;
  while (start <= text.size()) {
    size_t end = text.find('\n', start);
    if (end == std::string::npos) {
      end = text.size();
    }
    std::string line = text.substr(start, end - start);
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    result.push_back(line);
    if (end == text.size()) {
      break;
    }
    start = end + 1;
  }
  return result;
}

std::vector<std::string> fieldFromLines(const std::string &text,
                                        size_t fieldIndex) {
  std::vector<std::string> result;
  for (const auto &line : lines(text)) {
    auto fields = splitWords(line);
    if (fields.size() > fieldIndex) {
      result.push_back(fields[fieldIndex]);
    }
  }
  return result;
}

std::vector<std::string> uniqueInOrder(const std::vector<std::string> &input) {
  std::vector<std::string> result;
  for (const auto &item : input) {
    if (std::find(result.begin(), result.end(), item) == result.end()) {
      result.push_back(item);
    }
  }
  return result;
}

void showNumbered(const std::vector<std::string> &items) {
  std::cout << kTheme;
  for (size_t i = 0; i < items.size(); ++i) {
    std::cout << "[" << (i + 1) << "] " << items[i] << " \n";
  }
  std::cout << kReset;
}

std::string replaceSlashes(std::string value) {
  std::replace(value.begin(), value.end(), '/', '_');
  return value;
}

void pullDocker(PulledRootfs &pulled) {
  std::string image;
  while (true) {
    auto term = promptLine("Enter the string you want to search: ");
    if (!term) {
      fail();
    }
    auto search = capture({"rurima", "docker", "search", "-i", trim(*term), "-q"});
    std::vector<std::string> images;
    for (const auto &line : lines(search.output)) {
      if (line.find("Description:") != std::string::npos) {
        continue;
      }
      auto fields = splitWords(line);
      if (!fields.empty()) {
        images.push_back(fields[0]);
      }
    }
    images.push_back("continue");
    showNumbered(images);
    int number =
        selectRange("Select an image, or continue search: ", 1,
                    static_cast<int>(images.size()));
    image = images[static_cast<size_t>(number - 1)];
    if (image != "continue") {
      break;
    }
  }

  auto tagResult = capture({"rurima", "docker", "tag", "-i", image, "-q"});
  auto tags = fieldFromLines(tagResult.output, 1);
  showNumbered(tags);
  int tagNumber = selectRange("Select a tag: ", 1, static_cast<int>(tags.size()));
  std::string tag = tags[static_cast<size_t>(tagNumber - 1)];

  pulled.distro = replaceSlashes(image);
  pulled.version = tag;
  pulled.containerDir =
      paths::home + "/" + pulled.distro + "-" + pulled.version + "-" +
      pulled.name;
  auto pull = run({"rurima", "docker", "pull", "-q", "-i", image, "-t", tag, "-s",
                   pulled.containerDir});
  if (pull.status != 0) {
    fail();
  }
}

void pullLxc(PulledRootfs &pulled) {
  auto list = capture({"rurima", "lxc", "list", "-q"});
  auto distros = uniqueInOrder(fieldFromLines(list.output, 0));
  showNumbered(distros);
  int distroNumber =
      selectRange("Select a distro: ", 1, static_cast<int>(distros.size()));
  pulled.distro = distros[static_cast<size_t>(distroNumber - 1)];

  auto search =
      capture({"rurima", "lxc", "search", "-q", "-o", pulled.distro});
  auto versions =
      uniqueInOrder(fieldFromLines(search.output, 2));
  showNumbered(versions);
  int versionNumber =
      selectRange("Select the version: ", 1, static_cast<int>(versions.size()));
  pulled.version = versions[static_cast<size_t>(versionNumber - 1)];

  pulled.containerDir =
      paths::home + "/" + pulled.distro + "-" + pulled.version + "-" +
      pulled.name;
  auto pull = run({"rurima", "lxc", "pull", "-o", pulled.distro, "-v",
                   pulled.version, "-s", pulled.containerDir});
  if (pull.status != 0) {
    fail();
  }
}

} // namespace

PulledRootfs pullWithRurima() {
  std::cout << kTheme << "[1] dockerhub\n[2] LXC\n" << kReset;
  int source = selectRange("choose the source of rootfs: ", 1, 2);

  PulledRootfs pulled;
  pulled.name = std::to_string(std::time(nullptr));
  if (source == 1) {
    pullDocker(pulled);
  } else {
    pullLxc(pulled);
  }
  // Docker pull overwrote name only via TIME; LXC uses it in the directory.
  pulled.name = pulled.distro + "-" + pulled.version + "-" + pulled.name;
  return pulled;
}

PulledRootfs pullWithRootfstool() {
  makeDirs(paths::rootfs);

  auto mirrorResult = capture({"rootfstool", "m"});
  auto mirrors = splitWords(mirrorResult.output);
  showNumbered(mirrors);
  int mirrorNumber =
      selectRange("Select a mirror: ", 1, static_cast<int>(mirrors.size()));
  std::string mirror = mirrors[static_cast<size_t>(mirrorNumber - 1)];

  auto distroResult =
      capture({"rootfstool", "l", "-m", mirror});
  auto distros = fieldFromLines(distroResult.output, 1);
  showNumbered(distros);
  int distroNumber =
      selectRange("Select a distro: ", 1, static_cast<int>(distros.size()));
  std::string distro = distros[static_cast<size_t>(distroNumber - 1)];

  auto versionResult = capture({"rootfstool", "s", "-d", distro, "-m", mirror});
  auto versions = fieldFromLines(versionResult.output, 3);
  showNumbered(versions);
  int versionNumber =
      selectRange("Select the version: ", 1, static_cast<int>(versions.size()));
  std::string version = versions[static_cast<size_t>(versionNumber - 1)];

  std::string cachePath = paths::rootfs + "/" + distro + "-" + version +
                          ".tar.xz";
  if (!pathExists(cachePath)) {
    makeDirs(paths::tmp);
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator(paths::tmp, ec)) {
      std::string name = entry.path().filename().string();
      if (name.rfind("rootfs.tar.xz", 0) == 0) {
        std::filesystem::remove_all(entry.path(), ec);
      }
    }
    auto urlResult = capture({"rootfstool", "u", "-d", distro, "-v", version, "-m",
                          mirror});
    std::string url = trim(urlResult.output);

    RunOptions downloadOpts;
    downloadOpts.cwd = &paths::tmp;
    RunResult download;
    if (commandExists("axel")) {
      download = run({"axel", "-n", "16", url}, downloadOpts);
    } else if (commandExists("wget")) {
      download = run({"wget", "-O", "rootfs.tar.xz", url}, downloadOpts);
    } else if (commandExists("curl")) {
      download = run({"curl", "-L", "-o", "rootfs.tar.xz", url}, downloadOpts);
    } else {
      printError("No downloader found (axel, wget or curl)");
      std::exit(1);
    }
    if (download.status != 0) {
      fail();
    }
    std::string downloaded = paths::tmp + "/rootfs.tar.xz";
    if (!pathExists(downloaded)) {
      fail();
    }
    std::filesystem::rename(downloaded, cachePath, ec);
    if (ec) {
      ec.clear();
      std::filesystem::copy_file(downloaded, cachePath,
                                 std::filesystem::copy_options::overwrite_existing,
                                 ec);
      if (!ec) {
        std::filesystem::remove(downloaded, ec);
      } else {
        fail();
      }
    }
  }

  PulledRootfs pulled;
  pulled.distro = distro;
  pulled.version = version;
  pulled.name = distro + "-" + version + "-" +
                std::to_string(std::time(nullptr));
  pulled.containerDir = paths::home + "/" + pulled.name;
  pulled.rootfsPath = cachePath;
  return pulled;
}

} // namespace daijin
