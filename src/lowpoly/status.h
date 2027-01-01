// status.h
//
// The line of text in the window's bottom left corner: the window's size, and how long the
// last frame took to render.

#ifndef LOWPOLY_STATUS_H_
#define LOWPOLY_STATUS_H_

#include "richc/gfx/text.h"

// What draws the line: its font, whose tables are in the arena status_make was given, and a
// renderer.
typedef struct status {
    rc_font font;
    rc_text_renderer renderer;
} status;

// Make what draws the line to views of format, an rc_gfx_texture_format. Call it after rc_gfx_init.
// There is nothing to release: the GPU objects go with the device.
status status_make(uint8_t format, rc_arena *arena, rc_arena scratch);

// Draw the line over what is in pass, which shows a window of size pixels. render_time is how long
// the last frame took to record and submit, in nanoseconds, or 0 if there was none.
void status_draw(status *s, rc_gfx_render_pass pass, rc_vec2i size, uint64_t render_time, rc_arena scratch);

#endif // LOWPOLY_STATUS_H_
