#pragma once
#include "core/input.h"

// Android: the on-screen controls (TouchPad.java) as controller 1. Elsewhere all of this does nothing.
namespace touchpad {

extern bool g_on;  // the setting touch_controls

// GameInfo::pad: what the fingers hold is added to controller 1; another device in use puts the controls away
void Apply(int port, input::Pad& p);
// the editor over the paused game, opened from the menu; the overlay is told (kTouchDone) when it ends
void StartEdit();
void StopEdit();
bool Editing();

}  // namespace touchpad

namespace overlay {
constexpr unsigned kTouchDone = 0x8000 + 43;  // WM_APP: the editor's Done was tapped
constexpr unsigned kTouchMenu = 0x8000 + 44;  // the on-screen MENU button
bool Busy();                                  // a menu, a question or a progress panel is up
}  // namespace overlay
