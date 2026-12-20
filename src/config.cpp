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

std::string quoteConfigValue(const std::string &value) {
  std::string out = "\"";
  for (char ch : value) {
    if (ch == '\\' || ch == '"') {
      out.push_back('\\');
    }
    out.push_back(ch);
  }
  out.push_back('"');
  return out;
}

std::string configLine(const std::string &key, const std::string &value) {
  return key + "=" + quoteConfigValue(value);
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

bool updateContainerConfig(const std::string &path,
                           const ContainerConfigUpdate &update) {
  std::ifstream in(path);
  if (!in) {
    return false;
  }

  std::vector<std::string> lines;
  std::string line;
  while (std::getline(in, line)) {
    lines.push_back(line);
  }

  bool updatedBackend = !update.backend.has_value();
  bool updatedContainerDir = !update.containerDir.has_value();
  bool updatedExtraArgs = !update.extraArgs.has_value();

  std::vector<std::string> out;
  for (const auto &rawLine : lines) {
    std::string trimmed = trim(rawLine);
    if (trimmed.empty() || trimmed[0] == '#') {
      out.push_back(rawLine);
      continue;
    }
    size_t eq = trimmed.find('=');
    if (eq == std::string::npos) {
      out.push_back(rawLine);
      continue;
    }
    std::string key = trim(trimmed.substr(0, eq));
    if (key == "backend" && update.backend.has_value()) {
      if (!updatedBackend) {
        out.push_back(configLine("backend", *update.backend));
      }
      updatedBackend = true;
    } else if (key == "container_dir" && update.containerDir.has_value()) {
      if (!updatedContainerDir) {
        out.push_back(configLine("container_dir", *update.containerDir));
      }
      updatedContainerDir = true;
    } else if (key == "extra_args" && update.extraArgs.has_value()) {
      if (!updatedExtraArgs) {
        out.push_back(configLine("extra_args", *update.extraArgs));
      }
      updatedExtraArgs = true;
    } else {
      out.push_back(rawLine);
    }
  }

  if (!updatedBackend) {
    out.push_back(configLine("backend", *update.backend));
  }
  if (!updatedContainerDir) {
    out.push_back(configLine("container_dir", *update.containerDir));
  }
  if (!updatedExtraArgs) {
    out.push_back(configLine("extra_args", *update.extraArgs));
  }

  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) {
    return false;
  }
  for (const auto &outLine : out) {
    file << outLine << "\n";
  }
  return static_cast<bool>(file);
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
