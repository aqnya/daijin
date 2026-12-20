// SPDX-License-Identifier: MIT
#include "sroot/config.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <string>

namespace sroot {
namespace {

bool file_readable(const std::string& path) {
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) return false;
    if (!S_ISREG(st.st_mode)) return false;
    return ::access(path.c_str(), R_OK) == 0;
}

std::string upper_ascii(std::string value) {
    for (char& c : value) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return value;
}

bool parse_u32(const std::string& text, uint32_t* out) {
    if (text.empty()) return false;
    unsigned long long value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<unsigned long long>(c - '0');
        if (value > 0xffffffffULL) return false;
    }
    *out = static_cast<uint32_t>(value);
    return true;
}

bool parse_fake_id_value(const std::string& value, uint32_t* uid, uint32_t* gid) {
    size_t colon = value.find(':');
    std::string uid_part = colon == std::string::npos ? value : value.substr(0, colon);
    std::string gid_part = colon == std::string::npos ? value : value.substr(colon + 1);
    if (colon != std::string::npos && gid_part.find(':') != std::string::npos) return false;
    uint32_t parsed_uid = 0;
    uint32_t parsed_gid = 0;
    if (!parse_u32(uid_part, &parsed_uid)) return false;
    if (colon == std::string::npos) {
        parsed_gid = parsed_uid;
    } else if (!parse_u32(gid_part, &parsed_gid)) {
        return false;
    }
    *uid = parsed_uid;
    *gid = parsed_gid;
    return true;
}

}  // namespace

std::string usage_text() {
    return
        "Usage: sroot [OPTIONS] --root DIR [--] [COMMAND [ARGS...]]\n"
        "\n"
        "Run COMMAND inside a root filesystem without root privileges.\n"
        "\n"
        "Options:\n"
        "  -r, --root DIR             Host directory mapped to virtual / (or SROOT_ROOT)\n"
        "  -w, --cwd PATH             Initial working directory inside the guest (default: /)\n"
        "  -b, --bind HOST[:GUEST]    Bind HOST to GUEST; repeatable\n"
        "      --shim FILE            Path to the sroot shim library\n"
        "      --no-shim              Disable the shim\n"
        "      --no-proc              Disable automatic /proc mapping\n"
        "      --no-dev               Disable automatic /dev device nodes\n"
        "  -u, --fake-id[=UID[:GID]]  Report a synthetic UID/GID (default: 0:0)\n"
        "      --no-fake-id           Report the real UID/GID\n"
        "  -e, --env KEY=VALUE        Set a guest environment variable; repeatable\n"
        "  -v, --verbose              Print diagnostic information\n"
        "  -h, --help                 Show this help and exit\n"
        "  -V, --version              Show version information and exit\n"
        "\n"
        "COMMAND defaults to /bin/sh. Use '--' before a command whose name starts\n"
        "with '-'. Absolute and relative paths are resolved inside the virtual root.\n";
}

CliResult parse_cli(int argc, char** argv, Config* config) {
    CliResult result;
    config->root.clear();
    config->cwd = "/";
    config->binds.clear();
    config->shim_path.clear();
    config->use_shim = true;
    config->shim_explicit = false;
    config->proc_enabled = true;
    config->dev_enabled = true;
    config->fake_id = true;
    config->fake_uid = 0;
    config->fake_gid = 0;
    config->verbose = false;
    config->env.clear();
    config->command.clear();

    auto fail = [&](const std::string& message) {
        result.ok = false;
        result.error = message;
        return result;
    };

    std::vector<std::string> raw_binds;
    bool root_set = false;
    std::string root_value;
    bool shim_explicit = false;
    std::string shim_explicit_path;
    bool no_shim = false;

    int i = 1;
    while (i < argc) {
        std::string arg = argv[i];
        if (arg == "--") {
            ++i;
            break;
        }
        if (arg.size() > 2 && arg.rfind("--", 0) == 0) {
            std::string name = arg;
            std::string inline_value;
            bool has_inline_value = false;
            size_t eq = arg.find('=');
            if (eq != std::string::npos) {
                name = arg.substr(0, eq);
                inline_value = arg.substr(eq + 1);
                has_inline_value = true;
            }

            auto take_value = [&](std::string* value) -> bool {
                if (has_inline_value) {
                    *value = inline_value;
                    return true;
                }
                if (i + 1 >= argc) return false;
                *value = argv[++i];
                return true;
            };
            auto reject_value = [&]() -> bool {
                return !has_inline_value;
            };

            if (name == "--root") {
                if (!take_value(&root_value)) return fail("option '--root' requires an argument");
                root_set = true;
            } else if (name == "--cwd") {
                if (!take_value(&config->cwd)) return fail("option '--cwd' requires an argument");
            } else if (name == "--bind") {
                std::string value;
                if (!take_value(&value)) return fail("option '--bind' requires an argument");
                raw_binds.push_back(value);
            } else if (name == "--shim") {
                if (!take_value(&shim_explicit_path)) return fail("option '--shim' requires an argument");
                shim_explicit = true;
                no_shim = false;
            } else if (name == "--env") {
                std::string setting;
                if (!take_value(&setting)) return fail("option '--env' requires an argument");
                size_t equals = setting.find('=');
                if (equals == std::string::npos || equals == 0) {
                    return fail("invalid '--env' value '" + setting + "': expected KEY=VALUE");
                }
                config->env.emplace_back(setting.substr(0, equals), setting.substr(equals + 1));
            } else if (name == "--fake-id") {
                std::string value = has_inline_value ? inline_value : "0:0";
                uint32_t uid = 0;
                uint32_t gid = 0;
                if (!parse_fake_id_value(value, &uid, &gid)) {
                    return fail("invalid '--fake-id' value '" + value + "': expected UID[:GID]");
                }
                config->fake_id = true;
                config->fake_uid = uid;
                config->fake_gid = gid;
            } else if (name == "--no-shim") {
                if (!reject_value()) return fail("option '--no-shim' does not take a value");
                no_shim = true;
            } else if (name == "--no-proc") {
                if (!reject_value()) return fail("option '--no-proc' does not take a value");
                config->proc_enabled = false;
            } else if (name == "--no-dev") {
                if (!reject_value()) return fail("option '--no-dev' does not take a value");
                config->dev_enabled = false;
            } else if (name == "--no-fake-id") {
                if (!reject_value()) return fail("option '--no-fake-id' does not take a value");
                config->fake_id = false;
            } else if (name == "--verbose") {
                if (!reject_value()) return fail("option '--verbose' does not take a value");
                config->verbose = true;
            } else if (name == "--help") {
                if (!reject_value()) return fail("option '--help' does not take a value");
                result.help = true;
                return result;
            } else if (name == "--version") {
                if (!reject_value()) return fail("option '--version' does not take a value");
                result.version = true;
                return result;
            } else {
                return fail("unrecognized option '" + name + "'");
            }
        } else if (arg.size() > 1 && arg[0] == '-') {
            size_t pos = 1;
            while (pos < arg.size()) {
                char option = arg[pos++];
                auto short_value = [&](std::string* value) -> bool {
                    if (pos < arg.size()) {
                        *value = arg.substr(pos);
                        pos = arg.size();
                        return true;
                    }
                    if (i + 1 >= argc) return false;
                    *value = argv[++i];
                    return true;
                };
                switch (option) {
                    case 'r':
                        if (!short_value(&root_value)) return fail("option '-r' requires an argument");
                        root_set = true;
                        break;
                    case 'w':
                        if (!short_value(&config->cwd)) return fail("option '-w' requires an argument");
                        break;
                    case 'b': {
                        std::string value;
                        if (!short_value(&value)) return fail("option '-b' requires an argument");
                        raw_binds.push_back(value);
                        break;
                    }
                    case 'e': {
                        std::string setting;
                        if (!short_value(&setting)) return fail("option '-e' requires an argument");
                        size_t equals = setting.find('=');
                        if (equals == std::string::npos || equals == 0) {
                            return fail("invalid '-e' value '" + setting + "': expected KEY=VALUE");
                        }
                        config->env.emplace_back(setting.substr(0, equals), setting.substr(equals + 1));
                        break;
                    }
                    case 'u': {
                        std::string value;
                        if (pos < arg.size()) {
                            value = arg.substr(pos);
                            pos = arg.size();
                        } else {
                            value = "0:0";
                        }
                        uint32_t uid = 0;
                        uint32_t gid = 0;
                        if (!parse_fake_id_value(value, &uid, &gid)) {
                            return fail("invalid '--fake-id' value '" + value + "': expected UID[:GID]");
                        }
                        config->fake_id = true;
                        config->fake_uid = uid;
                        config->fake_gid = gid;
                        break;
                    }
                    case 'v':
                        config->verbose = true;
                        break;
                    case 'h':
                        result.help = true;
                        return result;
                    case 'V':
                        result.version = true;
                        return result;
                    default:
                        return fail(std::string("unrecognized option '-") + option + "'");
                }
            }
        } else {
            break;
        }
        ++i;
    }

    if (!root_set) {
        const char* from_env = ::getenv("SROOT_ROOT");
        if (from_env != nullptr && *from_env != '\0') {
            root_value = from_env;
            root_set = true;
        }
    }
    if (!root_set) {
        return fail("missing required option '--root' (or SROOT_ROOT)");
    }

    int err = 0;
    std::string canonical_root = canonical_host_path(root_value, &err);
    if (canonical_root.empty()) {
        return fail("cannot resolve root directory '" + root_value + "': " + errno_message(err));
    }
    struct stat st {};
    if (::stat(canonical_root.c_str(), &st) != 0) {
        return fail("cannot access root directory '" + canonical_root + "': " + errno_message(errno));
    }
    if (!S_ISDIR(st.st_mode)) {
        return fail("root path is not a directory: " + canonical_root);
    }
    config->root = canonical_root;

    if (config->cwd.empty() || config->cwd[0] != '/') {
        return fail("'--cwd' must be an absolute guest path");
    }
    std::string normalized_cwd = normalize_guest_path(config->cwd);
    if (normalized_cwd.empty()) {
        return fail("invalid '--cwd' path: " + config->cwd);
    }
    config->cwd = std::move(normalized_cwd);

    for (const std::string& spec : raw_binds) {
        std::string host_part;
        std::string guest_part;
        size_t colon = spec.find(':');
        if (colon == std::string::npos) {
            host_part = spec;
        } else {
            host_part = spec.substr(0, colon);
            guest_part = spec.substr(colon + 1);
        }
        if (host_part.empty()) {
            return fail("invalid '--bind' value '" + spec + "': expected HOST[:GUEST]");
        }
        std::string host = canonical_host_path(host_part, &err);
        if (host.empty()) {
            return fail("cannot resolve bind source '" + host_part + "': " + errno_message(err));
        }
        if (::stat(host.c_str(), &st) != 0) {
            return fail("cannot access bind source '" + host + "': " + errno_message(errno));
        }
        if (guest_part.empty()) {
            guest_part = host;
        }
        if (guest_part[0] != '/') {
            return fail("'--bind' target must be an absolute guest path: " + guest_part);
        }
        std::string guest = normalize_guest_path(guest_part);
        if (guest.empty()) {
            return fail("invalid '--bind' target: " + guest_part);
        }
        if (guest == "/") {
            return fail("'--bind' target must not be '/': use --root");
        }
        config->binds.push_back(Bind{guest, host});
    }

    if (shim_explicit && !no_shim) {
        config->shim_path = shim_explicit_path;
        config->use_shim = true;
        config->shim_explicit = true;
    } else if (no_shim) {
        config->use_shim = false;
        config->shim_path.clear();
    } else {
        config->use_shim = true;
    }

    for (; i < argc; ++i) config->command.emplace_back(argv[i]);
    if (config->command.empty()) config->command.emplace_back("/bin/sh");
    return result;
}

bool locate_shim(const std::string& exe_path, const std::string& explicit_path,
                 std::string* found, std::string* error) {
    found->clear();
    int err = 0;

    auto try_path = [&](const std::string& candidate, bool required) -> bool {
        if (candidate.empty()) return !required;
        std::string canonical = canonical_host_path(candidate, &err);
        if (canonical.empty() || !file_readable(canonical)) {
            if (required) {
                if (error) {
                    *error = "cannot load shim '" + candidate + "': " +
                             errno_message(canonical.empty() ? err : EACCES);
                }
                return false;
            }
            return true;
        }
        *found = canonical;
        return true;
    };

    if (!explicit_path.empty()) {
        if (!try_path(explicit_path, true)) return false;
        return true;
    }

    const char* env_shim = ::getenv("SROOT_SHIM");
    if (env_shim != nullptr && *env_shim != '\0') {
        if (!try_path(env_shim, true)) return false;
    }

    std::string dir = dirname_of(exe_path);
    std::vector<std::string> candidates;
    candidates.push_back(dir + "/libsroot_shim.so");
    candidates.push_back(dir + "/sroot_shim.so");
    candidates.push_back(dir + "/../lib/libsroot_shim.so");
    candidates.push_back(dir + "/../lib64/libsroot_shim.so");
#ifdef SROOT_DEFAULT_SHIM
    candidates.emplace_back(SROOT_DEFAULT_SHIM);
#endif
    for (const std::string& candidate : candidates) {
        if (!found->empty()) break;
        try_path(candidate, false);
    }
    return true;
}

bool locate_guest_libc_shim(const std::string& exe_path, const std::string& default_shim,
                            const std::string& libc_name, std::string* found) {
    found->clear();
    if (libc_name.empty() || libc_name == "unknown") return false;

    std::string filename = "libsroot_shim_" + libc_name + ".so";
    std::vector<std::string> candidates;

    std::string env_name = "SROOT_SHIM_" + upper_ascii(libc_name);
    const char* env_path = ::getenv(env_name.c_str());
    if (env_path != nullptr && *env_path != '\0') candidates.emplace_back(env_path);

    if (!default_shim.empty()) candidates.push_back(dirname_of(default_shim) + "/" + filename);
    std::string dir = dirname_of(exe_path);
    candidates.push_back(dir + "/" + filename);
    candidates.push_back(dir + "/../lib/" + filename);
    candidates.push_back(dir + "/../lib64/" + filename);
#ifdef SROOT_DEFAULT_SHIM
    candidates.push_back(dirname_of(SROOT_DEFAULT_SHIM) + "/" + filename);
#endif

    int err = 0;
    for (const std::string& candidate : candidates) {
        std::string canonical = canonical_host_path(candidate, &err);
        if (canonical.empty() || !file_readable(canonical)) continue;
        *found = canonical;
        return true;
    }
    return false;
}

}  // namespace sroot
