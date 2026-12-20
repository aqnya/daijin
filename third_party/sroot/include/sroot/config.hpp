// SPDX-License-Identifier: MIT
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "sroot/path.hpp"

namespace sroot {

struct Config {
    std::string root;                          // canonical host path
    std::string cwd = "/";                     // virtual working directory
    std::vector<Bind> binds;                   // host -> guest mappings
    std::string shim_path;                     // host path to LD_PRELOAD helper
    bool use_shim = true;
    bool shim_explicit = false;                // --shim / SROOT_SHIM was supplied
    bool proc_enabled = true;                  // auto /proc special directory
    bool dev_enabled = true;                   // auto /dev device-node whitelist
    bool fake_id = true;                       // --fake-id: report a synthetic uid/gid (default on)
    uint32_t fake_uid = 0;
    uint32_t fake_gid = 0;
    bool verbose = false;
    std::vector<std::pair<std::string, std::string>> env;
    std::vector<std::string> command;
};

struct CliResult {
    bool ok = true;
    bool help = false;
    bool version = false;
    std::string error;
};

CliResult parse_cli(int argc, char** argv, Config* config);

std::string usage_text();

// Finds the preload helper. If explicit_path is non-empty it must exist.
// Otherwise searches the executable directory and the conventional lib dirs.
// Returns an empty string (and no error) if no helper was found.
bool locate_shim(const std::string& exe_path, const std::string& explicit_path,
                 std::string* found, std::string* error);

// Finds a shim named libsroot_shim_<libc_name>.so next to the executable, the
// default shim, or the conventional lib directories. Used when the initial
// guest program uses a different libc than the host sroot build.
bool locate_guest_libc_shim(const std::string& exe_path, const std::string& default_shim,
                            const std::string& libc_name, std::string* found);

}  // namespace sroot
