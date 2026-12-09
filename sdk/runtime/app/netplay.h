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
#pragma once
#include <cstdint>

#include "core/input.h"

namespace netplay {

bool Active();
// main, before the game boots: waits (the window's messages pumped) until every PC is in, so the host's settings
// that change the game are everyone's from its first instruction
void Connect();
// the agreed controllers for frame f on the 4 ports, waiting for the other PCs as long as it takes
void Pads(uint32_t f, input::Pad out[4]);
// this PC's hash of the game's data after frame f
void NoteHash(uint32_t f, uint64_t h);
// the controller on this PC that plays a game port, -1 if a player on another PC does
int LocalController(int port);
// one line for the screen: ping, delay, waiting, out of sync
const char* Status();

}  // namespace netplay
