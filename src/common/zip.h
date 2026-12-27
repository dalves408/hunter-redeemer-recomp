#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Reads a .zip held in memory (stored and deflated files; no encryption, no zip64). Names are only names: nothing here
// writes to disk.
namespace zip {

struct Entry {
    std::string name;  // as in the zip, with / between folders
    uint32_t crc = 0, packed = 0, size = 0, at = 0;
    uint16_t method = 0, flags = 0;
};

bool List(const std::vector<uint8_t>& file, std::vector<Entry>& out);  // false: not a zip
bool Read(const std::vector<uint8_t>& file, const Entry& e, std::vector<uint8_t>& out);  // false: damaged, or unsupported

}  // namespace zip
