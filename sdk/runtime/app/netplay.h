// Online play: delay-based lockstep over UDP, up to 4 players on up to 4 PCs (the design of NHL Hitz Pro's).
// Every PC runs the whole game deterministically (det.h); only the controllers travel. At each frame a PC keeps its
// own controllers as its input for frame F + D (D, the input delay, from the measured ping), sends them, and waits
// until it has every player's input for frame F. The PCs form a star: each guest talks to the host only and the host
// passes on everyone's input, so what the host passes on is what every PC plays. A hash of the game's data travels
// with the input and catches PCs that drift apart.
//   HR_NETPLAY=host[:<port>[:<guests>]]   wait for <guests> PCs (1 to 3, default 1) on UDP <port> (default 47620)
//   HR_NETPLAY=join:<address>[:<port>]    join a host
//   HR_NETPLAY_PLAYERS=<n>                controllers on this PC that play (1 to 3, default 1)
//   HR_NETPLAY_DELAY=<frames>             smallest input delay (default 2)
//   HR_NETPLAY_NAME=<name>                this PC's player name
//   HR_NETPLAY_PEER=<address>:<port>,...  host: send to the guests there first, so no firewall rule is needed
//   HR_NETPLAY_LOCALPORT=<port>           join: from this UDP port (the one the host's HR_NETPLAY_PEER names)
// The host's players are the first ports, then each guest's in the order they joined.
//   HR_NETPLAY_OWN_SAVES=1                every PC plays on its own saves (tests with identical folders)
// The host's save folder is everyone's: a guest plays on a copy of it (<hdd>_online), its own saves untouched.
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "core/input.h"

namespace netplay {

bool Active();
// main, before Connect: the save folder this game boots on (a guest: the online copy)
std::string DataDir(const std::string& normal);
// main, before the game boots: waits (the window's messages pumped) until every PC is in, so the host's settings
// that change the game are everyone's from its first instruction
void Connect();
// the agreed controllers for frame f on the 4 ports, waiting for the other PCs as long as it takes
void Pads(uint32_t f, input::Pad out[4]);
// this PC's hash of the game's data after frame f
void NoteHash(uint32_t f, uint64_t h);
// the controller on this PC that plays a game port, -1 if a player on another PC does
int LocalController(int port);
// the memory unit in a game port's controller online (memcard.h): 1 its folder in dir, -1 none, 0 not online (the
// PC's own settings and cards). Each player's card is theirs: the others get a copy as the saves come in.
int CardFolder(int port, std::filesystem::path& dir);
// one line for the screen: ping, delay, waiting, out of sync
const char* Status();

// for the screens over the game (overlay.cpp)
struct Info {
    bool active = false, host = false, connected = false, gone = false, desync = false;
    bool receiving = false;          // the saves are on their way (guest: coming in; host: going out)
    int save_done = 0, save_total = 0;
    int rtt = 0, delay = 0;
    uint32_t waiting_ms = 0;         // the game has waited this long for waiting_for
    uint32_t gives_up_ms = 0;        // and drops them in this long, if they stay quiet
    std::string waiting_for;
    struct Player {
        std::string name;
        bool here = false, gone = false;
        int rtt = 0;
    };
    std::vector<Player> players;     // one per game port
};
Info GetInfo();
// a chat line to the others in the online game; false: nobody to send it to or too many waiting
bool Say(const std::string& text);
const char* MyName();
// tell the others this PC leaves (then restart offline)
void Leave();

}  // namespace netplay
