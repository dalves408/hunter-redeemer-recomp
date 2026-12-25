#pragma once
#include <cstdint>

namespace input {

// what the player holds, for button prompts. Nintendo's own pads are read by position: the console's A is the bottom
// button, marked B. NintendoLetters: a pad laid out like those that reports letters, there it is the one marked A
enum class Device : uint8_t { Xbox, PlayStation, Nintendo, NintendoLetters, Keyboard, Touch };
Device LastDevice();  // the one used last; before any was, what is plugged in
void Used(Device d);

// the console controller's report, analog buttons are 0-255
struct Pad {
    bool connected = false;
    uint16_t buttons = 0;  // dpad up/down/left/right, start, back, left thumb, right thumb
    uint8_t analog[8] = {};  // A B X Y black white left trigger right trigger
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;
};

void Init();  // window thread, before boot; the game code window starts it earlier
uint16_t HeldOnAnyController();  // face buttons as XINPUT_GAMEPAD_A/B/X/Y masks, GameInfo::pad left out
// the controller on that port, then GameInfo::pad
Pad Poll(int port);
void Rumble(int port, uint16_t left, uint16_t right);
// the pause menu: while blocked the game sees its controllers idle (still connected)
void SetBlocked(bool blocked);
// what a controller on the port holds now, gamepad only, ignoring SetBlocked: the menu's own navigation
Pad PollRaw(int port);

}  // namespace input
