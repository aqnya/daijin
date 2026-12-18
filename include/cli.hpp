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
#pragma once

#include <string>
#include <sys/stat.h>
#include <vector>

namespace daijin {

// Colors used by the original shell implementation.
inline constexpr const char *kTheme = "\033[1;38;2;254;228;208m";
inline constexpr const char *kReset = "\033[0m";
inline constexpr const char *kRed = "\033[31m";
inline constexpr const char *kYellow = "\033[33m";

struct EnvironmentVariable {
  std::string name;
  std::string value;
};

struct RunOptions {
  // Prefix the command with sudo.
  bool sudo = false;
  // Capture stdout instead of inheriting it.
  bool capture = false;
  // Bind stdin to the given data, like `printf ... | command`.
  const std::string *stdinData = nullptr;
  // Run in this directory.
  const std::string *cwd = nullptr;
  // Drop LD_PRELOAD for the child (Termux compatibility).
  bool unsetLdPreload = false;
  // Replace the child's entire environment when non-null.
  const std::vector<EnvironmentVariable> *environment = nullptr;
};

struct RunResult {
  int status = 0;
  std::string output;
};

// Runs an external command, returning its exit status and, when requested,
// its stdout.
RunResult run(const std::vector<std::string> &args, RunOptions opts = {});

// Runs an external command and captures its stdout.
RunResult capture(const std::vector<std::string> &args);

std::string trim(std::string s);
std::vector<std::string> splitWords(const std::string &s);
std::vector<std::string> splitShellWords(const std::string &s);
bool commandExists(const std::string &name);
std::string resolveExecutable(const std::string &name);
std::string currentExePath();

// Returns the clean environment used for processes inside a container.
std::vector<EnvironmentVariable>
containerEnvironment(const std::string &containerType);
// Replaces the current process environment.
void applyEnvironment(const std::vector<EnvironmentVariable> &environment);

void writeTextFile(const std::string &path, const std::string &content,
                   bool asRoot = false);
void appendTextFile(const std::string &path, const std::string &content,
                    bool asRoot = false);
void chmodPath(const std::string &path, mode_t mode, bool asRoot = false);
void makeDirs(const std::string &path, bool asRoot = false);
bool pathExists(const std::string &path);

void printError(const std::string &message);
void printTheme(const std::string &message);
[[noreturn]] void fail();

} // namespace daijin
