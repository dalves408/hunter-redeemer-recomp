// The online chat on a phone (from NHL Hitz Pro's phone_chat.c).
//
// The chat's PHONE button starts a small web server on this PC (TCP, the online port + 1). The QR code (and the
// address under it) opens the chat page (ui/phone_chat.html) on a phone on the same network or VPN. The address
// carries a code made for this PC; the page sends it with every request, so only a phone that saw the code can read
// or send. The page reads and sends through the lobby's chat (lobby.h): the lobby's, or the online game's.
//   GET  /                               the page
//   GET  /api/state?k=<code>&since=<n>   JSON: who is in, the status line, the chat lines from n on
//   POST /api/say?k=<code>               body: a message (60 characters at most), sent as this PC's player
#pragma once
#include <string>

namespace phone {

// start the server on port (and the next 9 when it is taken). key: the code ("": a new one). wait_ms: keep trying
// port itself this long first (after a restart the old game may still hold it). true when starting or running.
bool Start(int port, const std::string& key, int wait_ms);
int State();             // 0 off, 1 starting, 2 running, -1 failed (Url says why)
std::string Url();       // "http://<this PC>:<port>/#k=<code>", or why it failed
std::string Key();
int Port();
int Count();             // phones that asked in the last 5 s
// a QR code for text (byte mode, level L, versions 1-6: up to 134 bytes): n*n modules in mods (1 dark), n returned;
// 0 when it does not fit
int Qr(const char* text, unsigned char* mods, int max);

}  // namespace phone
