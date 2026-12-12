// Memory units: a card in the top slot of a controller is a folder on the PC. The title's hooks mount a card's
// folder as its device (\Device\MU_<n>), and the game's own memory unit code does the rest (drive letters F: to M:).
// Online play: a guest plays on the host's saves, so each guest's own saves come along as a card in their
// controller: the card is the guest's save folder itself (<hdd>\E\UDATA, a card's <title id> folder holds the
// title's saves as UDATA's does), its saved games and Hunters there to load and import, and what they save to it
// goes into their own saves. The other PCs get a copy before the game starts (netplay.cpp). The host's players
// have none: their saves are everyone's hard disk.
// Offline (settings: memory_cards, off by default) each controller n has its own card, <hdd>\MU\<n>.
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace app::memcard {

inline constexpr uint64_t kCapacity = 8ull << 20;  // an 8 MB memory unit
// a card's size: 8 MB, or what it holds and 4 MB more (a guest's saves can be more than a card holds)
uint64_t Capacity(const std::string& dir);

// main, before netplay::DataDir: this PC's own hdd folder (the cards are under it)
void SetHome(const std::filesystem::path& hdd);
// this PC's saves as a card, online (<hdd>\E\UDATA)
std::filesystem::path Saves();
// controller n's card offline (n from 0)
std::filesystem::path Own(int n);
// a card in the controller at port (0 to 3): the settings allow it, and online the player there brought one
bool Inserted(int port);
// its folder, utf-8; empty when there is none
std::string Folder(int port);

// a card's files as one blob: [count 4] then each [len 2][path][dir 1][time 8][size 8][data]; empty: no card
std::vector<uint8_t> Pack(const std::filesystem::path& dir);
// a blob into dir, which is emptied first; the files keep their times
bool Unpack(const std::vector<uint8_t>& blob, const std::filesystem::path& dir);

}  // namespace app::memcard
