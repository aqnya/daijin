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
#pragma once

#include <string>

namespace daijin {

// Downloads and extracts a Docker image into containerDir.
bool pullDockerImage(const std::string &image, const std::string &tag,
                     const std::string &containerDir,
                     std::string *errorMessage);

// Downloads and extracts an LXC rootfs image into containerDir.
bool pullLxcImage(const std::string &distro, const std::string &version,
                  const std::string &containerDir,
                  std::string *errorMessage);

} // namespace daijin
