#pragma once
#include <cstdio>
#include <string>

namespace kernel {

// fopen for the console's files on the host: the same modes ("rb", "r+b", "w+b"), but opened sharing read, write
// AND delete. The console lets a file be renamed or deleted while other handles have it open (Hunter: Redeemer
// writes a save into its Z: cache, keeps it open and moves it into the save folder); the C runtime's fopen does not
// share delete, so Windows refused the rename and the save failed ("Not enough free blocks"). Null on failure.
FILE* HostOpen(const std::string& path, const char* mode);

}  // namespace kernel
