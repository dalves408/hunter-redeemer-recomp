// The online lobby (F1's ONLINE tab), from NHL Hitz Pro's: before an online game the games keep running offline
// while the players meet here. The host's lobby listens on the online port (and answers SEARCH FOR HOST); a guest
// knocks until the host lets it in. Up to 3 guests and 4 players in all: each PC says how many play on it (couch
// players). The host passes the chat on and sends every guest the list of who is in. No time limit.
// START GAME (host only) sends GO; a guest answers and restarts into the online game (netplay.h), the host restarts
// once every guest has answered, and they meet before the game boots.
//
// The chat lines (lobby's and the online game's) are kept here for the menu, the pop-ups and the phone chat.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace lobby {

constexpr int kDefaultPort = 47620;

enum State { kOff, kWaiting, kTogether, kGo, kClosed };

// host on port, or knock on addr:port. name: the player's ("" = the PC's user name); players on this PC: 1..3.
// false when it cannot (Status says why).
bool Open(bool host, const std::string& addr, int port, const std::string& name, int players);
void Close(bool tell);  // tell: say goodbye to the others first
State GetState();
bool IsHost();          // the lobby's, or in the online game this PC's
bool Starting();        // host: START GAME sent, waiting for the guests to answer
bool Go();              // host: START GAME; false when nobody is in yet
std::string Status();
unsigned Rev();         // changes whenever something shown changes

struct Seat {
    std::string name;
    int players = 1, rtt = 0;
    bool you = false;
};
std::vector<Seat> Seats();  // the host first; in the online game, one per player

// the chat. who: 0 another player, 1 this PC, 2 the lobby / the game
struct Line {
    int who = 2;
    std::string name, text;
};
unsigned Total();                     // lines ever added
bool LineAt(unsigned i, Line& out);   // the newest 32 are kept
bool Say(const std::string& text);    // to everyone (lobby or online game); false: nobody to send it to
unsigned Heard(Line& newest);         // lines from others (and toasts) so far, and the newest: for the pop-up
void AddLine(int who, const std::string& name, const std::string& text, bool toast = false);  // netplay.cpp
void ResetChat();

// SEARCH FOR HOST: asks the local networks on the port; an open lobby answers
void FindStart(int port);
// 0 nothing, 1 searching, 2 done: addr (empty when none) and a line for the player
int FindResult(std::string& addr, std::string& msg);
// this PC's addresses for the others ("192.168.1.5, 100.64.0.2")
std::string LocalAddrs();

// window thread, every tick: after GO, restarts this game into the online game
void Poll();
// leave the online game (or a lobby): restart offline
[[noreturn]] void RestartOffline();

}  // namespace lobby
