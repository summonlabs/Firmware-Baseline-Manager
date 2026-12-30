// Copyright 2026 Summon Software Labs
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

#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "summon/fbm/cli.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <shellapi.h>

namespace {

// The narrow arguments of main have lost every character the active code page does
// not hold. The command line itself has not.
bool read_wide_arguments(std::vector<std::string>& arguments) {
  int count = 0;
  LPWSTR* const wide = ::CommandLineToArgvW(::GetCommandLineW(), &count);
  if (wide == nullptr) {
    return false;
  }
  bool complete = true;
  for (int index = 1; index < count && complete; ++index) {
    const int needed =
        ::WideCharToMultiByte(CP_UTF8, 0, wide[index], -1, nullptr, 0, nullptr, nullptr);
    std::string text(static_cast<std::size_t>(needed > 0 ? needed : 1), '\0');
    complete = needed > 0 && ::WideCharToMultiByte(CP_UTF8, 0, wide[index], -1, text.data(),
                                                   needed, nullptr, nullptr) == needed;
    text.pop_back();
    arguments.push_back(std::move(text));
  }
  ::LocalFree(wide);
  if (!complete) {
    arguments.clear();
  }
  return complete;
}

}  // namespace
#endif

int main(int argc, char** argv) {
  std::vector<std::string> arguments;
#if defined(_WIN32)
  if (read_wide_arguments(arguments)) {
    return summon::fbm::run_cli(arguments, std::cout, std::cerr);
  }
#endif
  arguments.reserve(static_cast<std::size_t>(argc > 0 ? argc - 1 : 0));
  for (int index = 1; index < argc; ++index) {
    arguments.emplace_back(argv[index]);
  }
  return summon::fbm::run_cli(arguments, std::cout, std::cerr);
}
