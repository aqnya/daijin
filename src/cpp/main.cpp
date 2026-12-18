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
#include "cli.hpp"
#include "commands.hpp"
#include "create.hpp"
#include "paths.hpp"
#include "proot.hpp"
#include "pull.hpp"

#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

void printHelp() {
  std::cout
      << "Daijin v" DAIJIN_VERSION "\n"
      << "Usage:\n"
      << "  daijin install docker <image> <tag> [--backend ruri|proot] [--name NAME]\n"
      << "  daijin install lxc <distro> <version> [--backend ruri|proot] [--name NAME]\n"
      << "  daijin install rootfstool <mirror> <distro> <version> \\\n"
      << "        [--backend ruri|proot] [--name NAME]\n"
      << "  daijin run <name>\n"
      << "  daijin remove <name>\n"
      << "  daijin register <name> <path> [--backend ruri|proot]\n"
      << "  daijin list\n"
      << "  daijin clean-rootfs\n"
      << "  daijin proot -r <dir> [-e \"extra args\"] [COMMAND...]\n"
      << "  daijin help\n"
      << "  daijin version\n"
      << "\n"
      << "Options:\n"
      << "  --backend ruri|proot  Container backend (default: proot)\n"
      << "  --name NAME           Container name (default: <distro>-<version>-<time>)\n"
      << "\n"
      << "No interactive prompts are used.\n"
      << "\n"
      << "Examples:\n"
      << "  daijin install docker alpine latest\n"
      << "  daijin install lxc alpine 3.20 --backend ruri\n"
      << "  daijin install rootfstool <mirror> alpine edge --name my-alpine\n"
      << "  daijin run my-alpine\n";
}

struct ParsedArguments {
  std::vector<std::string> positional;
  std::map<std::string, std::string> options;
};

bool parseArguments(int argc, char **argv, int start,
                    const std::set<std::string> &allowedOptions,
                    ParsedArguments &parsed) {
  for (int i = start; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--") {
      for (++i; i < argc; ++i) {
        parsed.positional.emplace_back(argv[i]);
      }
      break;
    }
    if (arg.rfind("--", 0) == 0) {
      std::string key = arg.substr(2);
      std::string value;
      bool hasValue = false;
      size_t equal = key.find('=');
      if (equal != std::string::npos) {
        value = key.substr(equal + 1);
        key = key.substr(0, equal);
        hasValue = true;
      }
      if (allowedOptions.find(key) == allowedOptions.end()) {
        daijin::printError("Unknown option: --" + key);
        return false;
      }
      if (!hasValue) {
        if (i + 1 >= argc) {
          daijin::printError("Missing value for --" + key);
          return false;
        }
        value = argv[++i];
      }
      parsed.options[key] = value;
    } else if (!arg.empty() && arg[0] == '-' && arg != "-") {
      daijin::printError("Unknown option: " + arg);
      return false;
    } else {
      parsed.positional.push_back(arg);
    }
  }
  return true;
}

std::string getOption(const ParsedArguments &parsed, const std::string &key,
                      const std::string &defaultValue) {
  auto it = parsed.options.find(key);
  return it == parsed.options.end() ? defaultValue : it->second;
}

std::string requiredBackend(const std::string &backend) {
  if (backend == "ruri" || backend == "proot") {
    return backend;
  }
  daijin::printError("Invalid backend: " + backend);
  return {};
}

int handleInstall(int argc, char **argv) {
  ParsedArguments parsed;
  if (!parseArguments(argc, argv, 2, {"backend", "name"}, parsed)) {
    printHelp();
    return 1;
  }
  if (parsed.positional.empty()) {
    daijin::printError("install requires a source: docker, lxc or rootfstool");
    printHelp();
    return 1;
  }

  std::string source = parsed.positional[0];
  daijin::PullRequest request;
  size_t expectedPositionals = 0;
  if (source == "docker") {
    request.source = daijin::RootfsSource::Docker;
    expectedPositionals = 3;
    if (parsed.positional.size() != expectedPositionals) {
      daijin::printError("usage: daijin install docker <image> <tag>");
      return 1;
    }
    request.image = daijin::trim(parsed.positional[1]);
    request.tag = daijin::trim(parsed.positional[2]);
  } else if (source == "lxc") {
    request.source = daijin::RootfsSource::Lxc;
    expectedPositionals = 3;
    if (parsed.positional.size() != expectedPositionals) {
      daijin::printError("usage: daijin install lxc <distro> <version>");
      return 1;
    }
    request.distro = daijin::trim(parsed.positional[1]);
    request.version = daijin::trim(parsed.positional[2]);
  } else if (source == "rootfstool") {
    request.source = daijin::RootfsSource::Rootfstool;
    expectedPositionals = 4;
    if (parsed.positional.size() != expectedPositionals) {
      daijin::printError(
          "usage: daijin install rootfstool <mirror> <distro> <version>");
      return 1;
    }
    request.mirror = daijin::trim(parsed.positional[1]);
    request.distro = daijin::trim(parsed.positional[2]);
    request.version = daijin::trim(parsed.positional[3]);
  } else {
    daijin::printError("Unknown install source: " + source);
    printHelp();
    return 1;
  }

  request.name = daijin::trim(getOption(parsed, "name", ""));
  std::string backend = daijin::trim(getOption(parsed, "backend", "proot"));
  backend = requiredBackend(backend);
  if (backend.empty()) {
    return 1;
  }

  daijin::CreateRequest createRequest;
  createRequest.rootfs = request;
  createRequest.backend = backend;
  return daijin::createContainer(createRequest);
}

int handleRegister(int argc, char **argv) {
  ParsedArguments parsed;
  if (!parseArguments(argc, argv, 2, {"backend"}, parsed)) {
    printHelp();
    return 1;
  }
  if (parsed.positional.size() != 2) {
    daijin::printError("usage: daijin register <name> <path>");
    return 1;
  }
  std::string name = daijin::trim(parsed.positional[0]);
  std::string path = daijin::trim(parsed.positional[1]);
  std::string backend = daijin::trim(getOption(parsed, "backend", "proot"));
  backend = requiredBackend(backend);
  if (backend.empty()) {
    return 1;
  }
  return daijin::registerContainer(name, path, backend);
}

int handleSingleName(const std::vector<std::string> &positional,
                     const std::string &usage,
                     int (*action)(const std::string &)) {
  if (positional.size() != 1) {
    daijin::printError("usage: " + usage);
    return 1;
  }
  return action(daijin::trim(positional[0]));
}

int handleNoArguments(int argc, char **argv, const std::string &usage,
                      int (*action)()) {
  ParsedArguments parsed;
  if (!parseArguments(argc, argv, 2, {}, parsed) ||
      !parsed.positional.empty()) {
    daijin::printError("usage: " + usage);
    return 1;
  }
  return action();
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    printHelp();
    return 1;
  }

  std::string command = argv[1];
  if (command == "help" || command == "--help" || command == "-h") {
    printHelp();
    return 0;
  }
  if (command == "version" || command == "--version") {
    std::cout << daijin::kTheme << "Daijin v" DAIJIN_VERSION << daijin::kReset
              << "\n";
    return 0;
  }

  daijin::makeDirs(daijin::paths::etc);
  daijin::makeDirs(daijin::paths::var);

  if (command == "proot") {
    return daijin::prootCli(argc - 2, argv + 2);
  }
  if (command == "list") {
    return handleNoArguments(argc, argv, "daijin list",
                             daijin::listContainers);
  }
  if (command == "clean-rootfs" || command == "clean") {
    return handleNoArguments(argc, argv, "daijin clean-rootfs",
                             daijin::clearRootfs);
  }
  if (command == "install") {
    return handleInstall(argc, argv);
  }
  if (command == "register") {
    return handleRegister(argc, argv);
  }
  if (command == "run" || command == "remove") {
    ParsedArguments parsed;
    if (!parseArguments(argc, argv, 2, {}, parsed)) {
      printHelp();
      return 1;
    }
    if (command == "run") {
      return handleSingleName(parsed.positional, "daijin run <name>",
                              daijin::runContainer);
    }
    return handleSingleName(parsed.positional, "daijin remove <name>",
                            daijin::removeContainer);
  }

  daijin::printError("Unknown command: " + command);
  printHelp();
  return 1;
}
