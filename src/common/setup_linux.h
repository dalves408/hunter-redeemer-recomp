// Linux: the AppImage is Setup and the game in one file (src/common/setup_linux.cpp)
#pragma once
#include <string>
#include <vector>

namespace setup {
// before anything else starts: -1 go on and start the game (HR_HOME is its folder), else the exit code
int Main(const std::vector<std::string>& args);
}  // namespace setup

