// roboto.c
//
// Roboto Regular's bytes. They are in an object file of their own, which the linker leaves out of a
// program that never asks for them.

#include "richc/font/roboto.h"

// Generated from fonts/Roboto-Regular.ttf by fonts/embed.cmake
static const uint8_t rc_font_roboto_bytes[] = {
#include "fonts/Roboto-Regular.ttf.inc"
};


rc_view_bytes rc_font_roboto(void)
{
    return rc_view_bytes_from_ptr(rc_font_roboto_bytes, RC_COUNT(rc_font_roboto_bytes));
}
