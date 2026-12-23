// Linux and Android: HostOpen (kernel/host_file.h). An open file can be renamed and deleted here as on the console.
#include "kernel/host_file.h"

namespace kernel {

FILE* HostOpen(const std::string& path, const char* mode) { return std::fopen(path.c_str(), mode); }

}  // namespace kernel
