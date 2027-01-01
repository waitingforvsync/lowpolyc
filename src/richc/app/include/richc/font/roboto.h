// font/roboto.h
//
// Roboto Regular, a font to draw text with when a program has none of its own. It is built into
// richc_app, and only programs that call this have it in them, all 300 KB of it.
//
// Roboto is Google's, under the Apache License 2.0, a copy of which has to go with any program that
// has it: fonts/Roboto-LICENSE.txt in richc_app's directory.

#ifndef RC_FONT_ROBOTO_H_
#define RC_FONT_ROBOTO_H_

#include "richc/bytes.h"

// The TrueType file's bytes, for rc_font_make.
rc_view_bytes rc_font_roboto(void);

#endif // RC_FONT_ROBOTO_H_
