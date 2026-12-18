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

#include <argparse.hpp>

#include <iostream>
#include <string>
#include <vector>

namespace {

using daijin::PullRequest;
using daijin::RootfsSource;

void addBackendOption(argparse::ArgumentParser &parser) {
  parser.add_argument("--backend")
      .help("container backend (default: proot)")
      .choices("ruri", "proot")
      .nargs(1);
}

void addNameOption(argparse::ArgumentParser &parser) {
  parser.add_argument("--name")
      .help("container name (default: <distro>-<version>-<time>)")
      .nargs(1);
}

void addInstallCommonOptions(argparse::ArgumentParser &parser) {
  addBackendOption(parser);
  addNameOption(parser);
}

std::string backendOf(const argparse::ArgumentParser &parser) {
  auto backend = parser.present<std::string>("--backend");
  return daijin::trim(backend.value_or("proot"));
}

std::string nameOf(const argparse::ArgumentParser &parser) {
  auto name = parser.present<std::string>("--name");
  return daijin::trim(name.value_or(""));
}

} // namespace

int main(int argc, char **argv) {
  argparse::ArgumentParser parser("daijin", "Daijin v" DAIJIN_VERSION);
  parser
      .add_description("Daijin container manager. No interactive prompts are "
                       "used.")
      .add_epilog(
          "Command usage:\n"
          "  daijin install docker <image> <tag> [--backend ruri|proot] [--name NAME]\n"
          "  daijin install lxc <distro> <version> [--backend ruri|proot] [--name NAME]\n"
          "  daijin install rootfstool <mirror> <distro> <version> \\\n"
          "        [--backend ruri|proot] [--name NAME]\n"
          "  daijin run <name>\n"
          "  daijin remove <name>\n"
          "  daijin register <name> <path> [--backend ruri|proot]\n"
          "  daijin list\n"
          "  daijin clean-rootfs\n"
          "  daijin proot -r <dir> [-e \"extra args\"] [COMMAND...]\n"
          "  daijin help\n"
          "  daijin version\n"
          "\n"
          "Options:\n"
          "  --backend ruri|proot  Container backend (default: proot)\n"
          "  --name NAME           Container name (default: <distro>-<version>-<time>)\n"
          "\n"
          "Examples:\n"
          "  daijin install docker alpine latest\n"
          "  daijin install lxc alpine 3.20 --backend ruri\n"
          "  daijin install rootfstool <mirror> alpine edge --name my-alpine\n"
          "  daijin run my-alpine\n"
          "  daijin proot -r ./rootfs /bin/sh");

  argparse::ArgumentParser installParser(
      "install", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  installParser.add_description(
      "Install a rootfs and create a container from it.");

  argparse::ArgumentParser dockerParser(
      "docker", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  dockerParser.add_description("Install a Docker image.");
  dockerParser.add_argument("image").help("Docker image name");
  dockerParser.add_argument("tag").help("Docker image tag");
  addInstallCommonOptions(dockerParser);
  installParser.add_subparser(dockerParser);

  argparse::ArgumentParser lxcParser(
      "lxc", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  lxcParser.add_description("Install an LXC image.");
  lxcParser.add_argument("distro").help("distribution name");
  lxcParser.add_argument("version").help("distribution version");
  addInstallCommonOptions(lxcParser);
  installParser.add_subparser(lxcParser);

  argparse::ArgumentParser rootfstoolParser(
      "rootfstool", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  rootfstoolParser.add_description("Install a rootfs with rootfstool.");
  rootfstoolParser.add_argument("mirror").help("LXC mirror name");
  rootfstoolParser.add_argument("distro").help("distribution name");
  rootfstoolParser.add_argument("version").help("distribution version");
  addInstallCommonOptions(rootfstoolParser);
  installParser.add_subparser(rootfstoolParser);

  parser.add_subparser(installParser);

  argparse::ArgumentParser runParser(
      "run", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  runParser.add_description("Run a container.");
  runParser.add_argument("name").help("container name");
  parser.add_subparser(runParser);

  argparse::ArgumentParser removeParser(
      "remove", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  removeParser.add_description("Remove a container.");
  removeParser.add_argument("name").help("container name");
  parser.add_subparser(removeParser);

  argparse::ArgumentParser registerParser(
      "register", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  registerParser.add_description(
      "Register an existing rootfs directory as a container.");
  registerParser.add_argument("name").help("container name");
  registerParser.add_argument("path").help("rootfs directory");
  addBackendOption(registerParser);
  parser.add_subparser(registerParser);

  argparse::ArgumentParser listParser(
      "list", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  listParser.add_description("List containers.");
  parser.add_subparser(listParser);

  argparse::ArgumentParser cleanRootfsParser(
      "clean-rootfs", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  cleanRootfsParser.add_description("Clean cached rootfs files.");
  parser.add_subparser(cleanRootfsParser);

  // Kept for compatibility with the old `clean` alias.
  argparse::ArgumentParser cleanParser(
      "clean", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  cleanParser.add_description("Alias for clean-rootfs.");
  parser.add_subparser(cleanParser);

  argparse::ArgumentParser prootParser(
      "proot", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  prootParser.add_description("Run a proot container.");
  prootParser.add_argument("-r", "--root-dir")
      .help("container rootfs directory")
      .required();
  prootParser.add_argument("-e", "--extra-args")
      .help("extra arguments passed to proot")
      .nargs(1);
  prootParser.add_argument("command")
      .help("command and arguments executed inside the container")
      .remaining();
  parser.add_subparser(prootParser);

  argparse::ArgumentParser helpParser(
      "help", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  helpParser.add_description("Show this help message.");
  parser.add_subparser(helpParser);

  argparse::ArgumentParser versionParser(
      "version", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  versionParser.add_description("Show version information.");
  parser.add_subparser(versionParser);

  try {
    parser.parse_args(argc, argv);
  } catch (const std::exception &e) {
    daijin::printError(e.what());
    return 1;
  }

  if (parser.is_subcommand_used("help")) {
    std::cout << parser.help().str();
    return 0;
  }
  if (parser.is_subcommand_used("version")) {
    std::cout << daijin::kTheme << "Daijin v" DAIJIN_VERSION << daijin::kReset
              << "\n";
    return 0;
  }

  const bool hasCommand =
      parser.is_subcommand_used("install") ||
      parser.is_subcommand_used("run") || parser.is_subcommand_used("remove") ||
      parser.is_subcommand_used("register") ||
      parser.is_subcommand_used("list") ||
      parser.is_subcommand_used("clean-rootfs") ||
      parser.is_subcommand_used("clean") || parser.is_subcommand_used("proot");
  if (!hasCommand) {
    std::cout << parser.help().str();
    return 1;
  }

  daijin::makeDirs(daijin::paths::etc);
  daijin::makeDirs(daijin::paths::var);

  if (parser.is_subcommand_used("install")) {
    PullRequest request;
    std::string backend;
    if (installParser.is_subcommand_used("docker")) {
      request.source = RootfsSource::Docker;
      request.image = daijin::trim(dockerParser.get<std::string>("image"));
      request.tag = daijin::trim(dockerParser.get<std::string>("tag"));
      request.name = nameOf(dockerParser);
      backend = backendOf(dockerParser);
    } else if (installParser.is_subcommand_used("lxc")) {
      request.source = RootfsSource::Lxc;
      request.distro = daijin::trim(lxcParser.get<std::string>("distro"));
      request.version = daijin::trim(lxcParser.get<std::string>("version"));
      request.name = nameOf(lxcParser);
      backend = backendOf(lxcParser);
    } else if (installParser.is_subcommand_used("rootfstool")) {
      request.source = RootfsSource::Rootfstool;
      request.mirror =
          daijin::trim(rootfstoolParser.get<std::string>("mirror"));
      request.distro =
          daijin::trim(rootfstoolParser.get<std::string>("distro"));
      request.version =
          daijin::trim(rootfstoolParser.get<std::string>("version"));
      request.name = nameOf(rootfstoolParser);
      backend = backendOf(rootfstoolParser);
    } else {
      daijin::printError(
          "install requires a source: docker, lxc or rootfstool");
      return 1;
    }

    daijin::CreateRequest createRequest;
    createRequest.rootfs = request;
    createRequest.backend = daijin::trim(backend);
    return daijin::createContainer(createRequest);
  }

  if (parser.is_subcommand_used("run")) {
    return daijin::runContainer(
        daijin::trim(runParser.get<std::string>("name")));
  }
  if (parser.is_subcommand_used("remove")) {
    return daijin::removeContainer(
        daijin::trim(removeParser.get<std::string>("name")));
  }
  if (parser.is_subcommand_used("register")) {
    return daijin::registerContainer(
        daijin::trim(registerParser.get<std::string>("name")),
        daijin::trim(registerParser.get<std::string>("path")),
        backendOf(registerParser));
  }
  if (parser.is_subcommand_used("list")) {
    return daijin::listContainers();
  }
  if (parser.is_subcommand_used("clean-rootfs") ||
      parser.is_subcommand_used("clean")) {
    return daijin::clearRootfs();
  }
  if (parser.is_subcommand_used("proot")) {
    daijin::ProotOptions options;
    options.containerDir = prootParser.get<std::string>("--root-dir");
    auto extraArgs = prootParser.present<std::string>("--extra-args");
    options.extraArgs = extraArgs.value_or("");
    if (auto command =
            prootParser.present<std::vector<std::string>>("command")) {
      options.command = *command;
    }
    return daijin::launchProot(options, true);
  }

  std::cout << parser.help().str();
  return 1;
}
