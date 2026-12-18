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
#include "config.hpp"

#include "cli.hpp"
#include "paths.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace daijin {
namespace {

std::string unquote(std::string value) {
  value = trim(value);
  if (value.size() >= 2) {
    char first = value.front();
    char last = value.back();
    if ((first == '"' && last == '"') || (first == '\'' && last == '\'')) {
      value = value.substr(1, value.size() - 2);
    }
  }
  std::string out;
  out.reserve(value.size());
  for (size_t i = 0; i < value.size(); ++i) {
    if (value[i] == '\\' && i + 1 < value.size()) {
      out.push_back(value[++i]);
    } else {
      out.push_back(value[i]);
    }
  }
  return out;
}

} // namespace

bool loadContainerConfig(const std::string &path, ContainerConfig &config) {
  std::ifstream in(path);
  if (!in) {
    return false;
  }
  std::string line;
  while (std::getline(in, line)) {
    line = trim(line);
    if (line.empty() || line[0] == '#') {
      continue;
    }
    size_t eq = line.find('=');
    if (eq == std::string::npos) {
      continue;
    }
    std::string key = trim(line.substr(0, eq));
    std::string value = unquote(line.substr(eq + 1));
    if (key == "backend") {
      config.backend = value;
    } else if (key == "container_dir") {
      config.containerDir = value;
    } else if (key == "extra_args") {
      config.extraArgs = value;
    }
  }
  return true;
}

std::vector<std::string> listContainerFiles() {
  std::vector<std::string> files;
  std::error_code ec;
  std::filesystem::directory_iterator it(paths::containers, ec);
  if (ec) {
    return files;
  }
  for (const auto &entry : it) {
    std::error_code entryEc;
    if (entry.is_directory(entryEc)) {
      continue;
    }
    files.push_back(entry.path().filename().string());
  }
  std::sort(files.begin(), files.end());
  return files;
}

std::string containerDisplayName(const std::string &fileName) {
  const std::string suffix = ".conf";
  if (fileName.size() > suffix.size() &&
      fileName.compare(fileName.size() - suffix.size(), suffix.size(), suffix) ==
          0) {
    return fileName.substr(0, fileName.size() - suffix.size());
  }
  return fileName;
}

} // namespace daijin
