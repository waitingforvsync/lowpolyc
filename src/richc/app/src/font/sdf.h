// font/sdf.h
//
// Private to the font code: rasterising an outline as a signed distance field.
//
// Each texel holds the distance from its centre to the nearest edge of the outline, positive
// inside and negative outside, in a byte: 127.5 + 127.5 d / spread, rounded half to even and kept
// within 0 to 255. The bytes span spread texels either side of the outline, and the shader gets a
// distance back as (2 v - 1) spread from v, the value it samples, from 0 to 1. Inside is by the
// nonzero winding rule, as TrueType has it, so contours may run either way round.
//
// Every edge counts, even one hidden inside another contour where two overlap. The distance falls
// to 0 along it, so it draws as a seam inside the glyph and dents the outline where it reaches it.
//
// The edges are in the image's own texel coordinates: x to the right and y down from its top-left
// corner, so that texel (x, y) is sampled at its centre, (x + 0.5, y + 0.5).

#ifndef RC_APP_FONT_SDF_H_
#define RC_APP_FONT_SDF_H_

#include "richc/image/image.h"

#include "ttf.h"

enum {
    // The widest and tallest image, so that a float holds every texel's centre exactly
    RC_SDF_MAX_SIZE = 1 << 23
};

// Rasterise edges into image, an R8 image, as a signed distance field reaching spread texels either
// side of the outline. spread must be positive, and each contour of edges closed.
void rc_sdf_rasterise(rc_image image, rc_view_ttf_edge edges, float spread, rc_arena scratch);

#endif // RC_APP_FONT_SDF_H_
