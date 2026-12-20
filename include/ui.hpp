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

namespace daijin::ui {

// Colors used by the original shell implementation.
inline constexpr const char *kTheme = "\033[1;38;2;254;228;208m";
inline constexpr const char *kReset = "\033[0m";
inline constexpr const char *kRed = "\033[31m";
inline constexpr const char *kYellow = "\033[33m";

void printError(const std::string &message);
void printTheme(const std::string &message);

void resetProgress();
void showProgress(double fraction);
void finishProgress();
void abortProgress();

} // namespace daijin::ui
