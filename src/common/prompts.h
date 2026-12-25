#pragma once
#include <cstdint>
#include <vector>

#include "core/input.h"

namespace gpu::texturedumper {
struct Image;
}

// The button prompts follow the device in use (resources/prompts.bin, drawn by art/make_prompts.py): the game's
// pictures of A, B, X, Y, L and R and its controller diagrams are drawn as that device's own buttons or keys.
namespace prompts {

input::Device Shown();  // the device used last, or the one chosen in the menus (button_prompts)

// GameInfo::art_size, art, art_now and art_image
bool ArtSize(uint32_t w, uint32_t h);
int Art(uint64_t key);
uint32_t ArtNow(int which);
bool ArtImage(uint32_t picture, gpu::texturedumper::Image& out);

enum Button { kA, kB, kX, kY, kLt, kRt };
// a button's picture, 128 x 128 BGRA, not premultiplied; null for an Xbox pad's, which the menus draw themselves
const uint32_t* Icon(Button b);
const char* Name(Button b);  // in a sentence

}  // namespace prompts
