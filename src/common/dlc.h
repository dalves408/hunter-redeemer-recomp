#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace dlc {

// Puts costume packs that were dropped in the wrong place under <home>/hdd, or in a TDATA folder beside the game, into
// <home>/hdd/E/TDATA/5655002d/$c/5655002d<offering>, where the game looks. Files are only moved; a pack that is there
// already is never replaced. Returns how many packs are in place; `notes` gets a line for each thing done or not usable.
int Organize(const std::filesystem::path& home, std::vector<std::string>& notes);

// Installs every costume pack found in a .zip, whatever the zip and its folders are called. A pack is known by what is in
// it (this game's title id, a costume archive); the console's signature in its header is not looked at, as each console
// writes its own. The checksums a pack lists for its own files tell a damaged one.
struct Result {
    int added = 0, present = 0;  // packs installed now, and those that were already
    std::string message;         // for the player
};
Result InstallZip(const std::vector<uint8_t>& zip, const std::filesystem::path& home);

// the packs in place: "Costume Set #1", ...
std::vector<std::string> Installed(const std::filesystem::path& home);

}  // namespace dlc
