// gfx/recorded.h
//
// Private to richc_app: whether a vertex buffer may be written to without changing what is yet to
// be drawn.

#ifndef RC_APP_GFX_RECORDED_H_
#define RC_APP_GFX_RECORDED_H_

#include "richc/gfx/gfx.h"

// True if commands recorded but not yet submitted have buffer as a vertex buffer. As writes to it
// come before they run, whenever they were recorded, they would see one made now.
bool rc_gfx_buffer_is_recorded(rc_gfx_buffer buffer);

#endif // RC_APP_GFX_RECORDED_H_
