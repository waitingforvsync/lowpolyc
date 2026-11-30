// rect_pack.h
//
// Packing rectangles into a container: a place for each of a set of sizes, so that none overlap
// and each keeps at least a given gap from the rest, with none needed at the container's edges. It
// is for texture atlases and anything else that knows all its rectangles before it starts.
//
// The algorithm is MaxRects with best short side fit. The free space is a list of the maximal empty
// rectangles, which may overlap one another. The sizes go in longest side first, each at the
// top-left corner of the free rectangle where the smaller of the two gaps it leaves is least. The
// new rectangle, grown by the gap, is then cut out of every free rectangle it overlaps, leaving
// their parts around it, and a part inside another free rectangle is dropped. Of sizes with the
// same longest side, the one given first goes in first. Rectangles are never rotated.
//
// The container's size is the caller's to choose. To find one that fits, try sizes in turn, such
// as growing powers of two from a lower bound on the area.
//
// The sizes, container and spacing are trusted: one out of range is a bug, caught by an assert.
// Sizes from untrusted data, such as a font's glyphs, are checked before they get here.

#ifndef RC_RECT_PACK_H_
#define RC_RECT_PACK_H_

#include "richc/math/array/vec2i.h"

enum {
    RC_RECT_PACK_MAX_SIZE = INT32_MAX / 2   // the most a side or the spacing may be, so they add
};

// Where a set of rectangles went.
typedef struct rc_rect_pack_result {
    rc_view_vec2i positions;   // each rectangle's top-left corner, in the order of the sizes
    bool packed;               // false if they did not all fit, when positions is {0}
} rc_rect_pack_result;

// Place every one of sizes in a container of the size given, at least spacing apart. A size with
// no width or no height takes no room, and goes at (0, 0). The positions go in arena, and
// everything temporary in scratch. If they don't all fit, arena is left as it was. Every side, and
// spacing, must be from 0 to RC_RECT_PACK_MAX_SIZE.
rc_rect_pack_result rc_rect_pack(rc_view_vec2i sizes, rc_vec2i container, int32_t spacing, rc_arena *arena, rc_arena scratch);

#endif // RC_RECT_PACK_H_
