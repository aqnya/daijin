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
#include "commands.hpp"
#include "config.hpp"
#include "create.hpp"
#include "paths.hpp"
#include "proot.hpp"
#include "pull.hpp"
#include "sroot.hpp"

#include <argparse.hpp>

#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

using daijin::PullRequest;
using daijin::RootfsSource;

void addBackendOption(argparse::ArgumentParser &parser) {
  parser.add_argument("--backend")
      .help("container backend (default: sroot)")
      .choices("proot", "sroot")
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
  return daijin::trim(backend.value_or("sroot"));
}

std::string nameOf(const argparse::ArgumentParser &parser) {
  auto name = parser.present<std::string>("--name");
  return daijin::trim(name.value_or(""));
}

} // namespace

int main(int argc, char **argv) {
  if (::geteuid() == 0) {
    daijin::ui::printError("Do not run daijin as root");
    return 1;
  }

  argparse::ArgumentParser parser("daijin", "Daijin v" DAIJIN_VERSION);
  parser
      .add_description("Daijin container manager");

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

  argparse::ArgumentParser configParser(
      "config", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  configParser.add_description(
      "View or modify the configuration of an existing container.");
  configParser.add_argument("name").help("container name");
  configParser.add_argument("--backend")
      .help("container backend")
      .choices("proot", "sroot")
      .nargs(1);
  configParser.add_argument("-e", "--extra-args")
      .help("extra arguments passed to the container backend")
      .nargs(1);
  configParser.add_argument("--container-dir")
      .help("container rootfs directory")
      .nargs(1);
  parser.add_subparser(configParser);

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

  argparse::ArgumentParser srootParser(
      "sroot", "Daijin v" DAIJIN_VERSION,
      argparse::default_arguments::help);
  srootParser.add_description("Run a sroot container.");
  srootParser.add_argument("-r", "--root-dir")
      .help("container rootfs directory")
      .required();
  srootParser.add_argument("-e", "--extra-args")
      .help("extra arguments passed to sroot")
      .nargs(1);
  srootParser.add_argument("command")
      .help("command and arguments executed inside the container")
      .remaining();
  parser.add_subparser(srootParser);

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
    daijin::ui::printError(e.what());
    return 1;
  }

  if (parser.is_subcommand_used("help")) {
    std::cout << parser.help().str();
    return 0;
  }
  if (parser.is_subcommand_used("version")) {
    std::cout << daijin::ui::kTheme << "Daijin v" DAIJIN_VERSION << daijin::ui::kReset
              << "\n";
    return 0;
  }

  const bool hasCommand =
      parser.is_subcommand_used("install") ||
      parser.is_subcommand_used("run") || parser.is_subcommand_used("remove") ||
      parser.is_subcommand_used("register") ||
      parser.is_subcommand_used("list") ||
      parser.is_subcommand_used("config") ||
      parser.is_subcommand_used("clean-rootfs") ||
      parser.is_subcommand_used("clean") || parser.is_subcommand_used("proot") ||
      parser.is_subcommand_used("sroot");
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
    } else {
      daijin::ui::printError("install requires a source: docker or lxc");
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
  if (parser.is_subcommand_used("config")) {
    daijin::ContainerConfigUpdate update;
    if (auto backend = configParser.present<std::string>("--backend")) {
      update.backend = daijin::trim(*backend);
    }
    if (auto directory =
            configParser.present<std::string>("--container-dir")) {
      update.containerDir = daijin::trim(*directory);
    }
    if (auto extraArgs = configParser.present<std::string>("--extra-args")) {
      update.extraArgs = *extraArgs;
    }
    return daijin::configureContainer(
        daijin::trim(configParser.get<std::string>("name")), update);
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
  if (parser.is_subcommand_used("sroot")) {
    daijin::SrootOptions options;
    options.containerDir = srootParser.get<std::string>("--root-dir");
    auto extraArgs = srootParser.present<std::string>("--extra-args");
    options.extraArgs = extraArgs.value_or("");
    if (auto command =
            srootParser.present<std::vector<std::string>>("command")) {
      options.command = *command;
    }
    return daijin::launchSroot(options, true);
  }

  std::cout << parser.help().str();
  return 1;
}
