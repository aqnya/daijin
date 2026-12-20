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
#include "ui.hpp"

#include <cstdio>
#include <iostream>
#include <sys/ioctl.h>
#include <unistd.h>

namespace daijin::ui {
namespace {

double lastProgress = -1.0;

} // namespace

void printError(const std::string &message) {
  std::cerr << kRed << message << kReset << "\n";
}

void printTheme(const std::string &message) {
  std::cout << kTheme << message << kReset << "\n";
}

void resetProgress() { lastProgress = -1.0; }

void showProgress(double fraction) {
  if (!isatty(STDOUT_FILENO)) {
    return;
  }
  if (fraction < 0.0) {
    return;
  }
  if (fraction > 1.0) {
    fraction = 1.0;
  }
  if (fraction - lastProgress < 0.005 && fraction < 1.0) {
    return;
  }
  lastProgress = fraction;
  struct winsize size {};
  unsigned short width = 40;
  if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col > 20) {
    width = static_cast<unsigned short>(size.ws_col - 12);
  }
  unsigned short filled = static_cast<unsigned short>(width * fraction);
  std::cout << "\r\033[?25l\033[32m[";
  std::cout << "\033[1;38;2;254;228;208m";
  for (unsigned short i = 0; i < filled; ++i) {
    std::cout << '/';
  }
  std::cout << "\033[0m";
  for (unsigned short i = filled; i < width; ++i) {
    std::cout << ' ';
  }
  char percent[32];
  std::snprintf(percent, sizeof(percent), "] %.2f%%", fraction * 100.0);
  std::cout << percent << "\033[0m" << std::flush;
}

void finishProgress() {
  if (isatty(STDOUT_FILENO)) {
    showProgress(1.0);
    std::cout << "\033[?25h\n" << std::flush;
  }
  resetProgress();
}

void abortProgress() {
  if (isatty(STDOUT_FILENO)) {
    std::cout << "\033[?25h\n" << std::flush;
  }
  resetProgress();
}

} // namespace daijin::ui
