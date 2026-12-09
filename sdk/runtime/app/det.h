// Deterministic runs: the groundwork for lockstep online play.
// With HR_DET set the kernel's deterministic scheduler (kernel.h, sched.cpp) runs the guest threads one at a time on a
// virtual clock, and the controllers are read once per frame, at the Swap. Two runs given the same controller presses
// on the same frames then compute the same game, frame for frame.
//   HR_DET=1                deterministic only
//   HR_DET=record:<file>    and write each frame's controllers to <file>
//   HR_DET=replay:<file>    the controllers come from <file> instead of the devices
//   HR_DET_HASH=<file>      a hash of the game's writable data each frame, and every 60 frames a hash of each
//                           4 KB of it and each 64 KB of the heap (tools/det_compare.py compares two runs)
//   HR_DET_DUMP=<folder>    every 600 frames the data and heap themselves (tools/det_dumpdiff.py)
//   HR_DET_STATS=1          the scheduler's counts each second in the log
#pragma once
#include <cstdint>

#include "core/input.h"

namespace det {

bool Enabled();
// the title's thread, once it has presented its first frame
bool GameThread();
// frames presented so far
uint32_t Frame();
// a guest clock read: the scheduler's virtual clock in nanoseconds
uint64_t Ns();
// the Swap, on the title's thread, after the frame went out: the next frame's controllers are read here
void EndFrame();
// the controller on that port for this frame; false when not deterministic (read the device)
bool PadFor(int port, input::Pad& out);

}  // namespace det
