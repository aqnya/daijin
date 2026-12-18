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
#include <cstdlib>
#include <ctime>
#include <filesystem>

namespace daijin {
namespace {

[[noreturn]] void inputError(const std::string &message) {
  printError(message);
  std::exit(1);
}

std::string replaceSlashes(std::string value) {
  std::replace(value.begin(), value.end(), '/', '_');
  return value;
}

bool validContainerName(const std::string &name) {
  return !name.empty() && name.find('/') == std::string::npos && name != "." &&
         name != "..";
}

std::string rootfsCachePath(const std::string &distro,
                            const std::string &version) {
  return paths::rootfs + "/" + distro + "-" + version + ".tar.xz";
}

std::string downloadRootfs(const std::string &mirror, const std::string &distro,
                           const std::string &version) {
  makeDirs(paths::rootfs);
  std::string cachePath = rootfsCachePath(distro, version);
  if (pathExists(cachePath)) {
    return cachePath;
  }

  makeDirs(paths::tmp);
  std::error_code ec;
  for (const auto &entry : std::filesystem::directory_iterator(paths::tmp, ec)) {
    std::string name = entry.path().filename().string();
    if (name.rfind("rootfs.tar.xz", 0) == 0) {
      std::filesystem::remove_all(entry.path(), ec);
    }
  }

  auto urlResult =
      capture({"rootfstool", "u", "-d", distro, "-v", version, "-m", mirror});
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
    inputError("No downloader found (axel, wget or curl)");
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
    std::filesystem::copy_file(
        downloaded, cachePath,
        std::filesystem::copy_options::overwrite_existing, ec);
    if (!ec) {
      std::filesystem::remove(downloaded, ec);
    } else {
      fail();
    }
  }
  return cachePath;
}

} // namespace

PulledRootfs pullRootfs(const PullRequest &request) {
  PulledRootfs pulled;
  pulled.name = request.name;

  switch (request.source) {
  case RootfsSource::Docker:
    if (request.image.empty() || request.tag.empty()) {
      inputError("docker source requires <image> and <tag>");
    }
    pulled.distro = replaceSlashes(request.image);
    pulled.version = request.tag;
    break;
  case RootfsSource::Lxc:
    if (request.distro.empty() || request.version.empty()) {
      inputError("lxc source requires <distro> and <version>");
    }
    pulled.distro = request.distro;
    pulled.version = request.version;
    break;
  case RootfsSource::Rootfstool:
    if (request.mirror.empty() || request.distro.empty() ||
        request.version.empty()) {
      inputError("rootfstool source requires <mirror>, <distro> and <version>");
    }
    pulled.distro = request.distro;
    pulled.version = request.version;
    break;
  }

  if (!pulled.name.empty() && !validContainerName(pulled.name)) {
    inputError("Invalid container name: " + pulled.name);
  }
  if (pulled.name.empty()) {
    pulled.name = pulled.distro + "-" + pulled.version + "-" +
                  std::to_string(std::time(nullptr));
  }
  pulled.containerDir = paths::home + "/" + pulled.name;

  if (request.source == RootfsSource::Docker) {
    RunOptions opts;
    opts.sudo = request.pullWithSudo;
    auto result = run({"rurima", "docker", "pull", "-q", "-i", request.image,
                       "-t", request.tag, "-s", pulled.containerDir},
                      opts);
    if (result.status != 0) {
      fail();
    }
  } else if (request.source == RootfsSource::Lxc) {
    RunOptions opts;
    opts.sudo = request.pullWithSudo;
    auto result = run({"rurima", "lxc", "pull", "-o", request.distro, "-v",
                       request.version, "-s", pulled.containerDir},
                      opts);
    if (result.status != 0) {
      fail();
    }
  } else {
    pulled.rootfsPath =
        downloadRootfs(request.mirror, request.distro, request.version);
  }

  return pulled;
}

} // namespace daijin
