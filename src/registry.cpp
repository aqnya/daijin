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
#include "registry.hpp"

#include "cli.hpp"
#include "paths.hpp"
#include "ui.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace daijin {
namespace {

// Minimal JSON parser for registry API responses.
struct JsonValue {
  enum class Type { Null, Bool, Number, String, Array, Object };

  Type type = Type::Null;
  bool boolean = false;
  double number = 0.0;
  std::string string;
  std::vector<JsonValue> array;
  std::map<std::string, JsonValue> object;

  const JsonValue *get(const std::string &key) const {
    if (type != Type::Object) {
      return nullptr;
    }
    auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
  }
};

class JsonParser {
public:
  explicit JsonParser(const std::string &text) : text_(text) {}

  bool parse(JsonValue &out) {
    skipSpace();
    if (!parseValue(out)) {
      return false;
    }
    skipSpace();
    return pos_ == text_.size();
  }

private:
  const std::string &text_;
  size_t pos_ = 0;

  void skipSpace() {
    while (pos_ < text_.size() &&
           std::isspace(static_cast<unsigned char>(text_[pos_]))) {
      ++pos_;
    }
  }

  bool consume(char expected) {
    if (pos_ >= text_.size() || text_[pos_] != expected) {
      return false;
    }
    ++pos_;
    return true;
  }

  bool parseValue(JsonValue &out) {
    skipSpace();
    if (pos_ >= text_.size()) {
      return false;
    }
    char ch = text_[pos_];
    if (ch == '{') {
      return parseObject(out);
    }
    if (ch == '[') {
      return parseArray(out);
    }
    if (ch == '"') {
      out.type = JsonValue::Type::String;
      return parseString(out.string);
    }
    if (ch == 't' && text_.compare(pos_, 4, "true") == 0) {
      pos_ += 4;
      out.type = JsonValue::Type::Bool;
      out.boolean = true;
      return true;
    }
    if (ch == 'f' && text_.compare(pos_, 5, "false") == 0) {
      pos_ += 5;
      out.type = JsonValue::Type::Bool;
      out.boolean = false;
      return true;
    }
    if (ch == 'n' && text_.compare(pos_, 4, "null") == 0) {
      pos_ += 4;
      out.type = JsonValue::Type::Null;
      return true;
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
      return parseNumber(out);
    }
    return false;
  }

  bool parseString(std::string &out) {
    if (!consume('"')) {
      return false;
    }
    out.clear();
    while (pos_ < text_.size()) {
      char ch = text_[pos_++];
      if (ch == '"') {
        return true;
      }
      if (ch != '\\') {
        out.push_back(ch);
        continue;
      }
      if (pos_ >= text_.size()) {
        return false;
      }
      char esc = text_[pos_++];
      switch (esc) {
      case '"':
        out.push_back('"');
        break;
      case '\\':
        out.push_back('\\');
        break;
      case '/':
        out.push_back('/');
        break;
      case 'b':
        out.push_back('\b');
        break;
      case 'f':
        out.push_back('\f');
        break;
      case 'n':
        out.push_back('\n');
        break;
      case 'r':
        out.push_back('\r');
        break;
      case 't':
        out.push_back('\t');
        break;
      case 'u': {
        if (pos_ + 4 > text_.size()) {
          return false;
        }
        uint32_t code = 0;
        for (int i = 0; i < 4; ++i) {
          char hex = text_[pos_++];
          code <<= 4;
          if (hex >= '0' && hex <= '9') {
            code |= static_cast<uint32_t>(hex - '0');
          } else if (hex >= 'a' && hex <= 'f') {
            code |= static_cast<uint32_t>(hex - 'a' + 10);
          } else if (hex >= 'A' && hex <= 'F') {
            code |= static_cast<uint32_t>(hex - 'A' + 10);
          } else {
            return false;
          }
        }
        if (code >= 0xD800 && code <= 0xDBFF && pos_ + 6 <= text_.size() &&
            text_[pos_] == '\\' && text_[pos_ + 1] == 'u') {
          pos_ += 2;
          uint32_t low = 0;
          for (int i = 0; i < 4; ++i) {
            char hex = text_[pos_++];
            low <<= 4;
            if (hex >= '0' && hex <= '9') {
              low |= static_cast<uint32_t>(hex - '0');
            } else if (hex >= 'a' && hex <= 'f') {
              low |= static_cast<uint32_t>(hex - 'a' + 10);
            } else if (hex >= 'A' && hex <= 'F') {
              low |= static_cast<uint32_t>(hex - 'A' + 10);
            } else {
              return false;
            }
          }
          if (low >= 0xDC00 && low <= 0xDFFF) {
            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
          }
        }
        appendUtf8(out, code);
        break;
      }
      default:
        return false;
      }
    }
    return false;
  }

  static void appendUtf8(std::string &out, uint32_t code) {
    if (code <= 0x7F) {
      out.push_back(static_cast<char>(code));
    } else if (code <= 0x7FF) {
      out.push_back(static_cast<char>(0xC0 | (code >> 6)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else if (code <= 0xFFFF) {
      out.push_back(static_cast<char>(0xE0 | (code >> 12)));
      out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (code >> 18)));
      out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
  }

  bool parseNumber(JsonValue &out) {
    size_t start = pos_;
    if (pos_ < text_.size() && text_[pos_] == '-') {
      ++pos_;
    }
    while (pos_ < text_.size() &&
           std::isdigit(static_cast<unsigned char>(text_[pos_]))) {
      ++pos_;
    }
    if (pos_ < text_.size() && text_[pos_] == '.') {
      ++pos_;
      while (pos_ < text_.size() &&
             std::isdigit(static_cast<unsigned char>(text_[pos_]))) {
        ++pos_;
      }
    }
    if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < text_.size() &&
          (text_[pos_] == '+' || text_[pos_] == '-')) {
        ++pos_;
      }
      while (pos_ < text_.size() &&
             std::isdigit(static_cast<unsigned char>(text_[pos_]))) {
        ++pos_;
      }
    }
    std::string value = text_.substr(start, pos_ - start);
    char *end = nullptr;
    errno = 0;
    out.number = std::strtod(value.c_str(), &end);
    if (end == value.c_str() || *end != '\0' || errno == ERANGE) {
      return false;
    }
    out.type = JsonValue::Type::Number;
    return true;
  }

  bool parseArray(JsonValue &out) {
    if (!consume('[')) {
      return false;
    }
    out.type = JsonValue::Type::Array;
    out.array.clear();
    skipSpace();
    if (consume(']')) {
      return true;
    }
    while (true) {
      JsonValue item;
      if (!parseValue(item)) {
        return false;
      }
      out.array.push_back(std::move(item));
      skipSpace();
      if (consume(']')) {
        return true;
      }
      if (!consume(',')) {
        return false;
      }
    }
  }

  bool parseObject(JsonValue &out) {
    if (!consume('{')) {
      return false;
    }
    out.type = JsonValue::Type::Object;
    out.object.clear();
    skipSpace();
    if (consume('}')) {
      return true;
    }
    while (true) {
      skipSpace();
      std::string key;
      if (!parseString(key)) {
        return false;
      }
      skipSpace();
      if (!consume(':')) {
        return false;
      }
      JsonValue value;
      if (!parseValue(value)) {
        return false;
      }
      out.object[key] = std::move(value);
      skipSpace();
      if (consume('}')) {
        return true;
      }
      if (!consume(',')) {
        return false;
      }
    }
  }
};

bool parseJson(const std::string &text, JsonValue &out) {
  JsonParser parser(text);
  return parser.parse(out);
}

std::string toLower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char ch) { return std::tolower(ch); });
  return value;
}

std::string urlEncode(const std::string &value) {
  static const char *kHex = "0123456789ABCDEF";
  std::string out;
  for (unsigned char ch : value) {
    if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
      out.push_back(static_cast<char>(ch));
    } else {
      out.push_back('%');
      out.push_back(kHex[ch >> 4]);
      out.push_back(kHex[ch & 0x0F]);
    }
  }
  return out;
}

std::string trimCopy(const std::string &value) {
  return trim(value);
}

std::string baseUrl(std::string mirror) {
  mirror = trimCopy(mirror);
  while (!mirror.empty() && mirror.back() == '/') {
    mirror.pop_back();
  }
  if (mirror.find("://") != std::string::npos) {
    return mirror;
  }
  return "https://" + mirror;
}

std::string joinUrl(const std::string &base, std::string path) {
  if (path.empty()) {
    return base;
  }
  if (path.front() == '/') {
    return base + path;
  }
  return base + "/" + path;
}

std::string unquoteConfigValue(std::string value) {
  value = trimCopy(value);
  if (value.size() >= 2) {
    char first = value.front();
    char last = value.back();
    if ((first == '"' && last == '"') || (first == '\'' && last == '\'')) {
      value = value.substr(1, value.size() - 2);
    }
  }
  return value;
}

std::map<std::string, std::string> loadRegistryConfig() {
  std::map<std::string, std::string> values;
  const std::string pathsToRead[] = {
      paths::config,
      paths::home + "/.config/daijin/config.conf",
  };
  for (const auto &configPath : pathsToRead) {
    std::ifstream input(configPath);
    if (!input) {
      continue;
    }
    std::string line;
    while (std::getline(input, line)) {
      line = trimCopy(line);
      if (line.empty() || line[0] == '#') {
        continue;
      }
      size_t equals = line.find('=');
      if (equals == std::string::npos) {
        continue;
      }
      std::string key = trimCopy(line.substr(0, equals));
      std::string value = unquoteConfigValue(line.substr(equals + 1));
      if ((key == "docker_mirror" || key == "lxc_mirror") && !value.empty()) {
        values[key] = value;
      }
    }
  }
  return values;
}

bool isChinaTimeZoneName(const std::string &zone) {
  static const char *kChinaZones[] = {
      "Asia/Shanghai", "Asia/Chongqing", "Asia/Harbin", "Asia/Urumqi",
      "Asia/Kashgar",  "Asia/Hong_Kong", "Asia/Macau",   "PRC",
      "CST-8",
  };
  for (const char *candidate : kChinaZones) {
    if (zone == candidate) {
      return true;
    }
  }
  return false;
}

std::string normalizeTimeZone(std::string zone) {
  zone = trimCopy(zone);
  if (!zone.empty() && zone.front() == ':') {
    zone.erase(zone.begin());
  }
  return zone;
}

bool isMainlandChinaRegion() {
  const char *tzEnv = std::getenv("TZ");
  if (tzEnv != nullptr && *tzEnv != '\0') {
    if (isChinaTimeZoneName(normalizeTimeZone(tzEnv))) {
      return true;
    }
  } else {
    std::ifstream zoneFile("/etc/timezone");
    std::string zone;
    if (zoneFile && std::getline(zoneFile, zone)) {
      if (isChinaTimeZoneName(normalizeTimeZone(zone))) {
        return true;
      }
    }
    char target[4096];
    ssize_t length = ::readlink("/etc/localtime", target, sizeof(target) - 1);
    if (length > 0) {
      target[length] = '\0';
      std::string zonePath(target);
      if (isChinaTimeZoneName(normalizeTimeZone(zonePath)) ||
          zonePath.find("/Asia/Shanghai") != std::string::npos ||
          zonePath.find("/Asia/Chongqing") != std::string::npos ||
          zonePath.find("/Asia/Harbin") != std::string::npos ||
          zonePath.find("/Asia/Urumqi") != std::string::npos ||
          zonePath.find("/Asia/Kashgar") != std::string::npos ||
          zonePath.find("/PRC") != std::string::npos) {
        return true;
      }
    }
  }

  std::time_t now = std::time(nullptr);
  struct tm local {};
  if (::localtime_r(&now, &local) != nullptr) {
    char offset[16];
    if (std::strftime(offset, sizeof(offset), "%z", &local) > 0 &&
        std::strcmp(offset, "+0800") == 0) {
      return true;
    }
  }
  return false;
}

std::string dockerMirror() {
  const char *env = std::getenv("DAIJIN_DOCKER_MIRROR");
  if (env != nullptr && *env != '\0') {
    return baseUrl(env);
  }
  auto config = loadRegistryConfig();
  auto configured = config.find("docker_mirror");
  if (configured != config.end()) {
    return baseUrl(configured->second);
  }
  if (isMainlandChinaRegion()) {
    return baseUrl("docker.mirrors.tuna.tsinghua.edu.cn");
  }
  return "https://registry-1.docker.io";
}

std::string lxcMirror() {
  const char *env = std::getenv("DAIJIN_LXC_MIRROR");
  if (env != nullptr && *env != '\0') {
    return baseUrl(env);
  }
  auto config = loadRegistryConfig();
  auto configured = config.find("lxc_mirror");
  if (configured != config.end()) {
    return baseUrl(configured->second);
  }
  if (isMainlandChinaRegion()) {
    return baseUrl("mirrors.tuna.tsinghua.edu.cn/lxc-images");
  }
  return "https://images.linuxcontainers.org";
}

std::string dockerArchitecture() {
#if defined(__aarch64__)
  return "arm64";
#elif defined(__x86_64__)
  return "amd64";
#elif defined(__arm__)
  return "arm";
#elif defined(__i386__)
  return "386";
#elif defined(__riscv) && __riscv_xlen == 64
  return "riscv64";
#elif defined(__loongarch64)
  return "loong64";
#elif defined(__powerpc64__) && defined(__LITTLE_ENDIAN__)
  return "ppc64le";
#elif defined(__s390x__)
  return "s390x";
#else
  return "amd64";
#endif
}

std::string lxcArchitecture() {
#if defined(__aarch64__)
  return "arm64";
#elif defined(__x86_64__)
  return "amd64";
#elif defined(__arm__)
  return "armhf";
#elif defined(__i386__)
  return "i386";
#elif defined(__riscv) && __riscv_xlen == 64
  return "riscv64";
#elif defined(__loongarch64)
  return "loongarch64";
#elif defined(__powerpc64__) && defined(__LITTLE_ENDIAN__)
  return "ppc64le";
#elif defined(__s390x__)
  return "s390x";
#else
  return "amd64";
#endif
}

std::string addLibraryPrefix(std::string image) {
  if (image.find('/') == std::string::npos) {
    return "library/" + image;
  }
  return image;
}

bool fetchText(const std::string &url,
               const std::vector<std::string> &headers, std::string &output,
               std::string *errorMessage) {
  std::vector<std::string> args = {"curl", "-fsSL"};
  for (const auto &header : headers) {
    args.push_back("-H");
    args.push_back(header);
  }
  args.push_back(url);
  RunResult result = capture(args);
  if (result.status != 0) {
    if (errorMessage != nullptr) {
      *errorMessage = "curl failed for " + url + " (exit code " +
                      std::to_string(result.status) + ")";
    }
    return false;
  }
  output = result.output;
  return true;
}

std::string headerValue(const std::string &headers, const std::string &name) {
  std::string result;
  std::istringstream input(headers);
  std::string line;
  std::string lowerName = toLower(name);
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    size_t colon = line.find(':');
    if (colon == std::string::npos) {
      continue;
    }
    if (toLower(trimCopy(line.substr(0, colon))) == lowerName) {
      result = trimCopy(line.substr(colon + 1));
    }
  }
  return result;
}

std::string authParam(const std::string &header, const std::string &name) {
  std::string lowerHeader = toLower(header);
  std::string lowerName = toLower(name);
  size_t from = 0;
  while (true) {
    size_t pos = lowerHeader.find(lowerName, from);
    if (pos == std::string::npos) {
      return {};
    }
    bool leftOk = pos == 0 ||
                  !std::isalnum(static_cast<unsigned char>(lowerHeader[pos - 1]));
    size_t after = pos + lowerName.size();
    while (after < header.size() &&
           std::isspace(static_cast<unsigned char>(header[after]))) {
      ++after;
    }
    if (leftOk && after < header.size() && header[after] == '=') {
      ++after;
      while (after < header.size() &&
             std::isspace(static_cast<unsigned char>(header[after]))) {
        ++after;
      }
      if (after < header.size() &&
          (header[after] == '"' || header[after] == '\'')) {
        char quote = header[after++];
        size_t end = header.find(quote, after);
        if (end == std::string::npos) {
          return {};
        }
        return header.substr(after, end - after);
      }
      size_t end = after;
      while (end < header.size() && header[end] != ',' &&
             !std::isspace(static_cast<unsigned char>(header[end]))) {
        ++end;
      }
      return header.substr(after, end - after);
    }
    from = pos + lowerName.size();
  }
}

std::string getDockerToken(const std::string &mirror, const std::string &image,
                           std::string *errorMessage) {
  (void)errorMessage;
  std::string v2Url = mirror + "/v2/";
  RunResult probe =
      capture({"curl", "-sS", "-L", "-I", "--max-time", "5", v2Url});
  std::string authHeader;
  if (probe.status == 0) {
    authHeader =
        headerValue(probe.output, "www-authenticate");
  }

  std::string realm = authParam(authHeader, "realm");
  std::string service = authParam(authHeader, "service");
  std::string tokenUrl;
  if (realm.empty()) {
    tokenUrl = mirror + "/token?service=" + urlEncode(mirror);
    tokenUrl += "&scope=repository%3A" + urlEncode(image) + "%3Apull";
  } else {
    tokenUrl = realm;
    tokenUrl += tokenUrl.find('?') == std::string::npos ? "?" : "&";
    if (!service.empty()) {
      tokenUrl += "service=" + urlEncode(service) + "&";
    }
    tokenUrl += "scope=repository%3A" + urlEncode(image) + "%3Apull";
  }

  std::string response;
  if (!fetchText(tokenUrl, {}, response, nullptr)) {
    return {};
  }
  JsonValue root;
  if (!parseJson(response, root)) {
    return {};
  }
  if (const JsonValue *token = root.get("token");
      token != nullptr && token->type == JsonValue::Type::String) {
    return token->string;
  }
  if (const JsonValue *token = root.get("access_token");
      token != nullptr && token->type == JsonValue::Type::String) {
    return token->string;
  }
  return {};
}

bool fetchManifest(const std::string &mirror, const std::string &image,
                   const std::string &reference, const std::string &token,
                   const std::string &accept, JsonValue &manifest,
                   std::string *errorMessage) {
  std::vector<std::string> headers = {"Accept: " + accept};
  if (!token.empty()) {
    headers.push_back("Authorization: Bearer " + token);
  }
  std::string url =
      mirror + "/v2/" + image + "/manifests/" + reference;
  std::string text;
  if (!fetchText(url, headers, text, errorMessage)) {
    return false;
  }
  if (!parseJson(text, manifest)) {
    if (errorMessage != nullptr) {
      *errorMessage = "invalid manifest JSON from " + url;
    }
    return false;
  }
  return true;
}

long long fetchContentLength(const std::string &url) {
  RunResult result = capture({"curl", "-sSIL", url});
  if (result.status != 0) {
    return -1;
  }
  long long size = -1;
  std::istringstream input(result.output);
  std::string line;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    size_t colon = line.find(':');
    if (colon == std::string::npos) {
      continue;
    }
    if (toLower(trimCopy(line.substr(0, colon))) != "content-length") {
      continue;
    }
    std::string value = trimCopy(line.substr(colon + 1));
    char *end = nullptr;
    errno = 0;
    long long parsed = std::strtoll(value.c_str(), &end, 10);
    if (end != value.c_str() && *end == '\0' && errno != ERANGE &&
        parsed > 0) {
      size = parsed;
    }
  }
  return size;
}

enum class Compression { Tar, Gzip, Xz, Zstd };

Compression detectCompression(const unsigned char *data, size_t length) {
  if (length >= 2 && data[0] == 0x1F && data[1] == 0x8B) {
    return Compression::Gzip;
  }
  if (length >= 6 && data[0] == 0xFD && data[1] == 0x37 && data[2] == 0x7A &&
      data[3] == 0x58 && data[4] == 0x5A && data[5] == 0x00) {
    return Compression::Xz;
  }
  if (length >= 4 && data[0] == 0x28 && data[1] == 0xB5 && data[2] == 0x2F &&
      data[3] == 0xFD) {
    return Compression::Zstd;
  }
  return Compression::Tar;
}

bool makePipe(int fds[2]) {
  if (::pipe(fds) != 0) {
    return false;
  }
  ::fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(fds[1], F_SETFD, FD_CLOEXEC);
  return true;
}

bool writeAll(int fd, const char *data, size_t size) {
  while (size > 0) {
    ssize_t written = ::write(fd, data, size);
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    if (written == 0) {
      return false;
    }
    data += written;
    size -= static_cast<size_t>(written);
  }
  return true;
}

int waitExitCode(pid_t pid) {
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  if (WIFEXITED(status)) {
    return WEXITSTATUS(status);
  }
  if (WIFSIGNALED(status)) {
    return 128 + WTERMSIG(status);
  }
  return 1;
}

bool spawnProcess(const std::vector<std::string> &args, int stdinFd,
                  int stdoutFd, pid_t *pid, std::string *errorMessage) {
  std::vector<char *> raw;
  raw.reserve(args.size() + 1);
  for (const auto &arg : args) {
    raw.push_back(const_cast<char *>(arg.c_str()));
  }
  raw.push_back(nullptr);
  pid_t child = ::fork();
  if (child < 0) {
    if (errorMessage != nullptr) {
      *errorMessage = "failed to fork";
    }
    return false;
  }
  if (child == 0) {
    if (stdinFd >= 0) {
      ::dup2(stdinFd, STDIN_FILENO);
    }
    if (stdoutFd >= 0) {
      ::dup2(stdoutFd, STDOUT_FILENO);
    }
    ::execvp(raw[0], raw.data());
    _exit(127);
  }
  *pid = child;
  return true;
}

bool spawnCurl(const std::string &url, const std::string &token, pid_t *pid,
               int *readFd, std::string *errorMessage) {
  int outputPipe[2];
  if (!makePipe(outputPipe)) {
    if (errorMessage != nullptr) {
      *errorMessage = "failed to create download pipe";
    }
    return false;
  }
  std::vector<std::string> args = {"curl", "-fsSL"};
  if (!token.empty()) {
    args.push_back("-H");
    args.push_back("Authorization: Bearer " + token);
  }
  args.push_back(url);
  if (!spawnProcess(args, -1, outputPipe[1], pid, errorMessage)) {
    ::close(outputPipe[0]);
    ::close(outputPipe[1]);
    return false;
  }
  ::close(outputPipe[1]);
  *readFd = outputPipe[0];
  return true;
}

bool spawnTar(const std::string &dir, Compression compression, pid_t *pid,
              int *writeFd, std::string *errorMessage) {
  int inputPipe[2];
  if (!makePipe(inputPipe)) {
    if (errorMessage != nullptr) {
      *errorMessage = "failed to create extraction pipe";
    }
    return false;
  }
  std::vector<std::string> args;
  bool useProot = ::geteuid() != 0 && commandExists("proot");
  if (useProot) {
    args = {"proot", "-0", "--link2symlink", "tar"};
  } else {
    args = {"tar"};
  }
  switch (compression) {
  case Compression::Gzip:
    args.push_back("-xpzf");
    break;
  case Compression::Xz:
    args.push_back("-xpJf");
    break;
  case Compression::Zstd:
    args.push_back("--zstd");
    args.push_back("-xpf");
    break;
  case Compression::Tar:
    args.push_back("-xpf");
    break;
  }
  args.push_back("-");
  args.push_back("-C");
  args.push_back(dir);
  if (!spawnProcess(args, inputPipe[0], -1, pid, errorMessage)) {
    ::close(inputPipe[0]);
    ::close(inputPipe[1]);
    return false;
  }
  ::close(inputPipe[0]);
  *writeFd = inputPipe[1];
  return true;
}

bool spawnSha256(pid_t *pid, int *writeFd, int *readFd,
                 std::string *errorMessage) {
  int inputPipe[2];
  int outputPipe[2];
  if (!makePipe(inputPipe) || !makePipe(outputPipe)) {
    ::close(inputPipe[0]);
    ::close(inputPipe[1]);
    if (errorMessage != nullptr) {
      *errorMessage = "failed to create checksum pipe";
    }
    return false;
  }
  std::vector<std::string> args = {"sha256sum"};
  if (!spawnProcess(args, inputPipe[0], outputPipe[1], pid, errorMessage)) {
    ::close(inputPipe[0]);
    ::close(inputPipe[1]);
    ::close(outputPipe[0]);
    ::close(outputPipe[1]);
    return false;
  }
  ::close(inputPipe[0]);
  ::close(outputPipe[1]);
  *writeFd = inputPipe[1];
  *readFd = outputPipe[0];
  return true;
}

bool downloadAndExtract(const std::string &url, const std::string &token,
                        const std::string &dir, long long expectedSize,
                        const std::string &expectedDigest,
                        std::string *errorMessage) {
  makeDirs(dir);

  pid_t curlPid = -1;
  int curlReadFd = -1;
  if (!spawnCurl(url, token, &curlPid, &curlReadFd, errorMessage)) {
    return false;
  }

  bool wantHash = expectedDigest.rfind("sha256:", 0) == 0 &&
                  commandExists("sha256sum");
  pid_t hashPid = -1;
  int hashWriteFd = -1;
  int hashReadFd = -1;
  if (wantHash &&
      !spawnSha256(&hashPid, &hashWriteFd, &hashReadFd, errorMessage)) {
    ::close(curlReadFd);
    (void)waitExitCode(curlPid);
    return false;
  }

  auto previousPipeHandler = std::signal(SIGPIPE, SIG_IGN);
  ui::resetProgress();

  pid_t tarPid = -1;
  int tarWriteFd = -1;
  bool tarStarted = false;
  bool failed = false;
  bool gotData = false;
  long long written = 0;
  char buffer[65536];

  while (true) {
    ssize_t count = ::read(curlReadFd, buffer, sizeof(buffer));
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      failed = true;
      break;
    }
    if (count == 0) {
      break;
    }
    gotData = true;
    if (!tarStarted) {
      Compression compression = detectCompression(
          reinterpret_cast<const unsigned char *>(buffer),
          static_cast<size_t>(count));
      if (!spawnTar(dir, compression, &tarPid, &tarWriteFd, errorMessage)) {
        failed = true;
        break;
      }
      tarStarted = true;
    }
    if (!writeAll(tarWriteFd, buffer, static_cast<size_t>(count))) {
      failed = true;
      break;
    }
    if (wantHash &&
        !writeAll(hashWriteFd, buffer, static_cast<size_t>(count))) {
      failed = true;
      break;
    }
    written += count;
    if (expectedSize > 0) {
      ui::showProgress(static_cast<double>(written) /
                       static_cast<double>(expectedSize));
    }
  }

  ::close(curlReadFd);
  if (tarStarted) {
    ::close(tarWriteFd);
  }
  if (wantHash) {
    ::close(hashWriteFd);
  }
  std::signal(SIGPIPE, previousPipeHandler);

  int curlStatus = waitExitCode(curlPid);
  int tarStatus = tarStarted ? waitExitCode(tarPid) : 1;
  std::string hashOutput;
  if (wantHash) {
    char hashBuffer[256];
    ssize_t count = 0;
    while ((count = ::read(hashReadFd, hashBuffer, sizeof(hashBuffer))) > 0) {
      hashOutput.append(hashBuffer, static_cast<size_t>(count));
    }
    ::close(hashReadFd);
    (void)waitExitCode(hashPid);
  }

  if (!gotData || failed || curlStatus != 0 || tarStatus != 0) {
    ui::abortProgress();
    if (errorMessage != nullptr) {
      *errorMessage = "failed to pull or extract " + url;
    }
    return false;
  }
  if (wantHash) {
    std::string actual = trimCopy(hashOutput);
    size_t space = actual.find_first_of(" \t");
    if (space != std::string::npos) {
      actual = actual.substr(0, space);
    }
    if (toLower(actual) != toLower(expectedDigest.substr(7))) {
      ui::abortProgress();
      if (errorMessage != nullptr) {
        *errorMessage = "sha256 mismatch for layer " + expectedDigest;
      }
      return false;
    }
  }
  ui::finishProgress();
  return true;
}

const JsonValue *selectManifestForArch(const JsonValue &index,
                                       const std::string &arch) {
  const JsonValue *manifests = index.get("manifests");
  if (manifests == nullptr || manifests->type != JsonValue::Type::Array) {
    return nullptr;
  }
  for (const auto &entry : manifests->array) {
    const JsonValue *platform = entry.get("platform");
    if (platform == nullptr) {
      continue;
    }
    const JsonValue *os = platform->get("os");
    const JsonValue *architecture = platform->get("architecture");
    if (os != nullptr && os->type == JsonValue::Type::String &&
        os->string == "linux" && architecture != nullptr &&
        architecture->type == JsonValue::Type::String &&
        architecture->string == arch) {
      return &entry;
    }
  }
  return nullptr;
}

} // namespace

bool pullDockerImage(const std::string &image, const std::string &tag,
                     const std::string &containerDir,
                     std::string *errorMessage) {
  if (!commandExists("curl")) {
    if (errorMessage != nullptr) {
      *errorMessage = "curl is required to pull Docker images";
    }
    return false;
  }
  const std::string normalizedImage = addLibraryPrefix(image);
  const std::string arch = dockerArchitecture();
  const std::string mirror = dockerMirror();
  const std::string acceptIndex =
      "application/vnd.docker.distribution.manifest.list.v2+json, "
      "application/vnd.oci.image.index.v1+json, "
      "application/vnd.docker.distribution.manifest.v2+json, "
      "application/vnd.oci.image.manifest.v1+json";
  const std::string acceptManifest =
      "application/vnd.docker.distribution.manifest.v2+json, "
      "application/vnd.oci.image.manifest.v1+json";

  std::string token = getDockerToken(mirror, normalizedImage, errorMessage);
  JsonValue manifest;
  if (!fetchManifest(mirror, normalizedImage, tag, token, acceptIndex,
                     manifest, errorMessage)) {
    return false;
  }

  if (manifest.get("layers") == nullptr) {
    const JsonValue *selected = selectManifestForArch(manifest, arch);
    if (selected == nullptr) {
      if (errorMessage != nullptr) {
        *errorMessage = "no manifest found for architecture " + arch;
      }
      return false;
    }
    const JsonValue *digest = selected->get("digest");
    if (digest == nullptr || digest->type != JsonValue::Type::String ||
        digest->string.empty()) {
      if (errorMessage != nullptr) {
        *errorMessage = "manifest entry has no digest";
      }
      return false;
    }
    if (!fetchManifest(mirror, normalizedImage, digest->string, token,
                       acceptManifest, manifest, errorMessage)) {
      return false;
    }
  }

  const JsonValue *layers = manifest.get("layers");
  if (layers == nullptr || layers->type != JsonValue::Type::Array) {
    if (errorMessage != nullptr) {
      *errorMessage = "image manifest contains no layers";
    }
    return false;
  }

  makeDirs(containerDir);
  for (size_t i = 0; i < layers->array.size(); ++i) {
    const JsonValue &layer = layers->array[i];
    const JsonValue *digest = layer.get("digest");
    if (digest == nullptr || digest->type != JsonValue::Type::String ||
        digest->string.empty()) {
      if (errorMessage != nullptr) {
        *errorMessage = "layer has no digest";
      }
      return false;
    }
    long long expectedSize = -1;
    if (const JsonValue *size = layer.get("size");
        size != nullptr && size->type == JsonValue::Type::Number &&
        size->number > 0) {
      expectedSize = static_cast<long long>(size->number);
    }
    std::string shortDigest = digest->string;
    if (shortDigest.rfind("sha256:", 0) == 0) {
      shortDigest = shortDigest.substr(7, 16);
    } else if (shortDigest.size() > 16) {
      shortDigest = shortDigest.substr(0, 16);
    }
    if (isatty(STDOUT_FILENO)) {
      std::cout << "Pulling " << shortDigest << " as layer-" << i << "\n"
                << std::flush;
    }
    std::string url = mirror + "/v2/" + normalizedImage + "/blobs/" +
                      digest->string;
    if (!downloadAndExtract(url, token, containerDir, expectedSize,
                            digest->string, errorMessage)) {
      return false;
    }
  }
  return true;
}

bool pullLxcImage(const std::string &distro, const std::string &version,
                  const std::string &containerDir,
                  std::string *errorMessage) {
  if (!commandExists("curl")) {
    if (errorMessage != nullptr) {
      *errorMessage = "curl is required to pull LXC images";
    }
    return false;
  }
  const std::string mirror = lxcMirror();
  const std::string arch = lxcArchitecture();
  std::string indexText;
  if (!fetchText(mirror + "/meta/1.0/index-system", {}, indexText,
                 errorMessage)) {
    return false;
  }

  std::string imageDir;
  std::istringstream input(indexText);
  std::string line;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    std::vector<std::string> fields;
    size_t start = 0;
    while (true) {
      size_t semi = line.find(';', start);
      fields.push_back(line.substr(
          start, semi == std::string::npos ? std::string::npos : semi - start));
      if (semi == std::string::npos) {
        break;
      }
      start = semi + 1;
    }
    if (fields.size() < 6) {
      continue;
    }
    if (fields[0] == distro && fields[1] == version && fields[2] == arch &&
        fields[3] == "default") {
      imageDir = trimCopy(fields[5]);
      break;
    }
  }
  if (imageDir.empty()) {
    if (errorMessage != nullptr) {
      *errorMessage = "LXC image not found: " + distro + " " + version +
                      " (" + arch + ")";
    }
    return false;
  }

  std::string url = joinUrl(mirror, imageDir);
  if (!url.empty() && url.back() != '/') {
    url.push_back('/');
  }
  url += "rootfs.tar.xz";

  if (isatty(STDOUT_FILENO)) {
    std::cout << "Pulling rootfs.tar.xz\n" << std::flush;
  }
  long long expectedSize = fetchContentLength(url);
  return downloadAndExtract(url, "", containerDir, expectedSize, "",
                            errorMessage);
}

} // namespace daijin
