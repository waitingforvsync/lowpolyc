// gfx/present.h
//
// Private to richc_app: what the app's frame loop asks of gfx.

#ifndef RC_APP_GFX_PRESENT_H_
#define RC_APP_GFX_PRESENT_H_

#include "richc/macros.h"

// Show what render drew into the surface's texture, and move the surface on to a new texture for
// the next frame. Natively this waits for the display, which paces the frame loop. Returns false
// if nothing was shown, because there is no device or render never took the texture (as with a
// canvas), so nothing waited.
bool rc_gfx_present(void);

#endif // RC_APP_GFX_PRESENT_H_
