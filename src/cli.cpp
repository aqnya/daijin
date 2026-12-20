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
#include "cli.hpp"
#include "ui.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>

namespace daijin {

RunResult run(const std::vector<std::string> &args, RunOptions opts) {
  RunResult result;
  if (args.empty()) {
    result.status = 1;
    return result;
  }

  std::vector<std::string> argv;
  if (opts.sudo) {
    argv.emplace_back("sudo");
  }
  argv.insert(argv.end(), args.begin(), args.end());

  int outPipe[2] = {-1, -1};
  int inPipe[2] = {-1, -1};
  if (opts.capture && pipe(outPipe) != 0) {
    result.status = 127;
    return result;
  }
  if (opts.stdinData != nullptr && pipe(inPipe) != 0) {
    if (opts.capture) {
      close(outPipe[0]);
      close(outPipe[1]);
    }
    result.status = 127;
    return result;
  }

  pid_t pid = fork();
  if (pid < 0) {
    if (opts.capture) {
      close(outPipe[0]);
      close(outPipe[1]);
    }
    if (opts.stdinData != nullptr) {
      close(inPipe[0]);
      close(inPipe[1]);
    }
    result.status = 127;
    return result;
  }

  if (pid == 0) {
    if (opts.capture) {
      dup2(outPipe[1], STDOUT_FILENO);
      close(outPipe[0]);
      close(outPipe[1]);
    }
    if (opts.stdinData != nullptr) {
      dup2(inPipe[0], STDIN_FILENO);
      close(inPipe[0]);
      close(inPipe[1]);
    }
    if (opts.cwd != nullptr) {
      (void)chdir(opts.cwd->c_str());
    }
    if (opts.environment != nullptr) {
      applyEnvironment(*opts.environment);
    }
    if (opts.unsetLdPreload) {
      unsetenv("LD_PRELOAD");
    }
    std::vector<char *> raw;
    raw.reserve(argv.size() + 1);
    for (auto &arg : argv) {
      raw.push_back(const_cast<char *>(arg.c_str()));
    }
    raw.push_back(nullptr);
    execvp(raw[0], raw.data());
    _exit(127);
  }

  if (opts.capture) {
    close(outPipe[1]);
  }
  if (opts.stdinData != nullptr) {
    close(inPipe[0]);
    const char *data = opts.stdinData->data();
    size_t remaining = opts.stdinData->size();
    while (remaining > 0) {
      ssize_t written = write(inPipe[1], data, remaining);
      if (written <= 0) {
        break;
      }
      data += written;
      remaining -= static_cast<size_t>(written);
    }
    close(inPipe[1]);
  }

  if (opts.capture) {
    char buffer[4096];
    ssize_t got = 0;
    while ((got = read(outPipe[0], buffer, sizeof(buffer))) > 0) {
      result.output.append(buffer, static_cast<size_t>(got));
    }
    close(outPipe[0]);
  }

  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  if (WIFEXITED(status)) {
    result.status = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    result.status = 128 + WTERMSIG(status);
  } else {
    result.status = 1;
  }
  return result;
}

RunResult capture(const std::vector<std::string> &args) {
  RunOptions opts;
  opts.capture = true;
  return run(args, opts);
}

std::string trim(std::string s) {
  size_t begin = 0;
  while (begin < s.size() &&
         std::isspace(static_cast<unsigned char>(s[begin]))) {
    ++begin;
  }
  size_t end = s.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
    --end;
  }
  return s.substr(begin, end - begin);
}

std::vector<std::string> splitWords(const std::string &s) {
  std::vector<std::string> words;
  size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) {
      ++i;
    }
    size_t start = i;
    while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) {
      ++i;
    }
    if (i > start) {
      words.push_back(s.substr(start, i - start));
    }
  }
  return words;
}

std::vector<std::string> splitShellWords(const std::string &s) {
  std::vector<std::string> words;
  std::string current;
  bool tokenStarted = false;
  bool inSingle = false;
  bool inDouble = false;
  for (size_t i = 0; i < s.size(); ++i) {
    char ch = s[i];
    if (inSingle) {
      if (ch == '\'') {
        inSingle = false;
      } else {
        current.push_back(ch);
      }
      continue;
    }
    if (inDouble) {
      if (ch == '"') {
        inDouble = false;
      } else if (ch == '\\' && i + 1 < s.size()) {
        current.push_back(s[++i]);
      } else {
        current.push_back(ch);
      }
      continue;
    }
    if (ch == '\'') {
      inSingle = true;
      tokenStarted = true;
    } else if (ch == '"') {
      inDouble = true;
      tokenStarted = true;
    } else if (ch == '\\' && i + 1 < s.size()) {
      current.push_back(s[++i]);
      tokenStarted = true;
    } else if (std::isspace(static_cast<unsigned char>(ch))) {
      if (tokenStarted) {
        words.push_back(current);
        current.clear();
        tokenStarted = false;
      }
    } else {
      current.push_back(ch);
      tokenStarted = true;
    }
  }
  if (tokenStarted) {
    words.push_back(current);
  }
  return words;
}

std::vector<EnvironmentVariable>
containerEnvironment(const std::string &containerType) {
  return {
      {"PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"},
      {"HOME", "/root"},
      {"USER", "root"},
      {"LOGNAME", "root"},
      {"SHELL", "/bin/sh"},
      {"TMPDIR", "/tmp"},
      {"TERM", "xterm-256color"},
      {"LANG", "en_US.UTF-8"},
      {"container", containerType},
  };
}

void applyEnvironment(const std::vector<EnvironmentVariable> &environment) {
  clearenv();
  for (const auto &variable : environment) {
    setenv(variable.name.c_str(), variable.value.c_str(), 1);
  }
}

std::string resolveExecutable(const std::string &name) {
  if (name.find('/') != std::string::npos) {
    return name;
  }
  const char *pathEnv = std::getenv("PATH");
  if (pathEnv == nullptr) {
    return {};
  }
  std::string path = pathEnv;
  size_t start = 0;
  while (start <= path.size()) {
    size_t end = path.find(':', start);
    if (end == std::string::npos) {
      end = path.size();
    }
    std::string dir = path.substr(start, end - start);
    if (dir.empty()) {
      dir = ".";
    }
    std::string candidate = dir + "/" + name;
    if (access(candidate.c_str(), X_OK) == 0) {
      return candidate;
    }
    if (end == path.size()) {
      break;
    }
    start = end + 1;
  }
  return {};
}

bool commandExists(const std::string &name) {
  if (name.find('/') != std::string::npos) {
    return access(name.c_str(), X_OK) == 0;
  }
  const char *pathEnv = std::getenv("PATH");
  if (pathEnv == nullptr) {
    return false;
  }
  std::string path = pathEnv;
  size_t start = 0;
  while (start <= path.size()) {
    size_t end = path.find(':', start);
    if (end == std::string::npos) {
      end = path.size();
    }
    std::string dir = path.substr(start, end - start);
    if (dir.empty()) {
      dir = ".";
    }
    std::string candidate = dir + "/" + name;
    if (access(candidate.c_str(), X_OK) == 0) {
      return true;
    }
    if (end == path.size()) {
      break;
    }
    start = end + 1;
  }
  return false;
}

std::string currentExePath() {
  char buffer[4096];
  ssize_t length = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
  if (length <= 0) {
    return {};
  }
  buffer[length] = '\0';
  return std::string(buffer);
}

void makeDirs(const std::string &path, bool asRoot) {
  if (path.empty()) {
    return;
  }
  RunOptions opts;
  opts.sudo = asRoot;
  (void)run({"mkdir", "-p", path}, opts);
}

void writeTextFile(const std::string &path, const std::string &content,
                   bool asRoot) {
  std::filesystem::path fsPath(path);
  if (fsPath.has_parent_path()) {
    makeDirs(fsPath.parent_path().string(), asRoot);
  }
  if (asRoot) {
    RunOptions opts;
    opts.sudo = true;
    opts.capture = true;
    opts.stdinData = &content;
    (void)run({"tee", path}, opts);
    return;
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << content;
}

void appendTextFile(const std::string &path, const std::string &content,
                    bool asRoot) {
  if (asRoot) {
    RunOptions opts;
    opts.sudo = true;
    opts.capture = true;
    opts.stdinData = &content;
    (void)run({"tee", "-a", path}, opts);
    return;
  }
  std::ofstream out(path, std::ios::binary | std::ios::app);
  out << content;
}

void chmodPath(const std::string &path, mode_t mode, bool asRoot) {
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "%o", static_cast<unsigned int>(mode));
  RunOptions opts;
  opts.sudo = asRoot;
  (void)run({"chmod", buffer, path}, opts);
}

bool pathExists(const std::string &path) {
  std::error_code ec;
  return std::filesystem::exists(path, ec);
}

std::string guestRootShell(const std::string &containerDir) {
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
    if (fields.size() >= 7 && fields[2] == "0") {
      const std::string &shell = fields[6];
      if (!shell.empty() && shell[0] == '/' &&
          pathExists(containerDir + shell)) {
        return shell;
      }
      break;
    }
  }
  return "/bin/sh";
}

void fail() {
  ui::printError("Daijin got an error");
  std::exit(1);
}

} // namespace daijin
