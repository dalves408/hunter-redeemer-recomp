// Linux and Android: the pictures that are resources of the Windows executable (resources/hunter_redeemer.rc)
#ifndef _WIN32
#include <cstddef>

#include "ui_resources.h"

#define EMBED(name, file)                                                                  \
    __asm__(".pushsection .rodata\n.balign 16\n.globl " #name "\n" #name ":\n.incbin \"" \
            HR_RESOURCES "/" file "\"\n.globl " #name "_end\n" #name "_end:\n.byte 0\n.popsection\n"); \
    extern "C" const unsigned char name[], name##_end[]
EMBED(hr_ui_strip, "ui_strip.bmp");
EMBED(hr_ui_glyph, "ui_glyph.bmp");

const unsigned char* HostResource(int id, size_t* size) {
    const unsigned char* at = id == IDB_UI_STRIP ? hr_ui_strip : id == IDB_UI_GLYPH ? hr_ui_glyph : nullptr;
    const unsigned char* end = id == IDB_UI_STRIP ? hr_ui_strip_end : hr_ui_glyph_end;
    *size = at ? size_t(end - at) : 0;
    return at;
}
#endif
