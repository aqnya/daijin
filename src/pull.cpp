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
#include "pull.hpp"

#include "cli.hpp"
#include "ui.hpp"
#include "paths.hpp"
#include "registry.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>

namespace daijin {
namespace {

[[noreturn]] void inputError(const std::string &message) {
  ui::printError(message);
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
  }

  if (!pulled.name.empty() && !validContainerName(pulled.name)) {
    inputError("Invalid container name: " + pulled.name);
  }
  if (pulled.name.empty()) {
    pulled.name = pulled.distro + "-" + pulled.version + "-" +
                  std::to_string(std::time(nullptr));
  }
  pulled.containerDir = paths::rootfs + "/" + pulled.name;
  makeDirs(paths::rootfs);

  if (request.source == RootfsSource::Docker) {
    std::string errorMessage;
    if (!pullDockerImage(request.image, request.tag, pulled.containerDir,
                         &errorMessage)) {
      ui::printError(errorMessage);
      fail();
    }
  } else {
    std::string errorMessage;
    if (!pullLxcImage(request.distro, request.version, pulled.containerDir,
                      &errorMessage)) {
      ui::printError(errorMessage);
      fail();
    }
  }

  return pulled;
}

} // namespace daijin
