// font/ttf.c
//
// Every read gives 0 past the end of its bytes, so malformed data can give wrong numbers but never
// a read outside the font. Where a wrong number would matter, as a length, a count or an offset,
// it is checked before use. Views of records are cut only from bytes known to hold them.
//
// Parsing finds the tables through the directory and checks what every font needs. Glyphs are
// read on demand: loca gives a glyph's bytes in glyf, and their header says whether it is simple
// or a composite. A simple glyph's points are decoded into scratch: its flags, with run-length
// repeats, come first and say how many bytes each x and y takes, so the xs and ys are then read
// side by side as deltas, and each point is made whole. Its contours become edges as TrueType
// defines them: two off-curve points in a row imply an on-curve point midway between them, and a
// contour with no on-curve point at all starts midway between its last point and its first.
//
// A composite is flattened depth first. Each component is a glyph, a linear map and either an
// offset or a pair of points to match: a point of the composite's parts so far, and one of the
// component's own once its linear map is applied. Matching flattens the component in place, then
// moves its parts by the difference between the two points.

#include "ttf.h"

// ---- what the data holds ----

enum {
    RC_TTF_VERSION_TRUETYPE = 0x00010000,
    RC_TTF_VERSION_APPLE = 0x74727565,       // 'true'

    RC_TTF_TAG_CMAP = 0x636d6170,
    RC_TTF_TAG_GLYF = 0x676c7966,
    RC_TTF_TAG_HEAD = 0x68656164,
    RC_TTF_TAG_HHEA = 0x68686561,
    RC_TTF_TAG_HMTX = 0x686d7478,
    RC_TTF_TAG_LOCA = 0x6c6f6361,
    RC_TTF_TAG_MAXP = 0x6d617870,

    RC_TTF_DIRECTORY_SIZE = 12,              // before the table records
    RC_TTF_RECORD_SIZE = 16,
    RC_TTF_HEAD_SIZE = 54,
    RC_TTF_MAXP_SIZE = 6,
    RC_TTF_HHEA_SIZE = 36,
    RC_TTF_GLYPH_HEADER_SIZE = 10,

    // Where fields are, from the start of their table
    RC_TTF_HEAD_UNITS_PER_EM = 18,
    RC_TTF_HEAD_LOCA_FORMAT = 50,
    RC_TTF_MAXP_GLYPH_COUNT = 4,
    RC_TTF_HHEA_ASCENT = 4,
    RC_TTF_HHEA_DESCENT = 6,
    RC_TTF_HHEA_LINE_GAP = 8,
    RC_TTF_HHEA_METRIC_COUNT = 34,
    RC_TTF_GLYPH_X_MIN = 2,

    RC_TTF_LEAST_UNITS_PER_EM = 16,
    RC_TTF_MOST_UNITS_PER_EM = 16384
};

// A simple glyph's point flags
enum {
    RC_TTF_ON_CURVE = 0x01,
    RC_TTF_X_SHORT = 0x02,                   // x is a byte, not a word
    RC_TTF_Y_SHORT = 0x04,
    RC_TTF_REPEAT = 0x08,                    // the next byte counts more points with these flags
    RC_TTF_X_SAME_OR_POSITIVE = 0x10,        // a byte's sign, or with a word, x unchanged
    RC_TTF_Y_SAME_OR_POSITIVE = 0x20
};

// A composite's component flags
enum {
    RC_TTF_ARGS_ARE_WORDS = 0x0001,
    RC_TTF_ARGS_ARE_OFFSETS = 0x0002,        // rather than points to match
    RC_TTF_HAS_SCALE = 0x0008,
    RC_TTF_MORE_COMPONENTS = 0x0020,
    RC_TTF_HAS_XY_SCALE = 0x0040,
    RC_TTF_HAS_TWO_BY_TWO = 0x0080,
    RC_TTF_SCALED_OFFSET = 0x0800,           // the offset is scaled along with the component
    RC_TTF_UNSCALED_OFFSET = 0x1000
};


// ---- reading ----

// True if data holds size bytes from offset.
static bool rc_ttf_has(rc_view_bytes data, uint32_t offset, uint32_t size)
{
    return offset <= data.num && size <= data.num - offset;
}


// The big-endian uint16 at offset, or 0 past the end.
static uint32_t rc_ttf_u16(rc_view_bytes data, uint32_t offset)
{
    if (!rc_ttf_has(data, offset, 2)) {
        return 0;
    }

    return (uint32_t)rc_view_bytes_get(data, offset) << 8 | rc_view_bytes_get(data, offset + 1);
}


// The big-endian int16 at offset, or 0 past the end.
static int32_t rc_ttf_i16(rc_view_bytes data, uint32_t offset)
{
    return (int16_t)rc_ttf_u16(data, offset);
}


// The big-endian uint32 at offset, or 0 past the end.
static uint32_t rc_ttf_u32(rc_view_bytes data, uint32_t offset)
{
    if (!rc_ttf_has(data, offset, 4)) {
        return 0;
    }

    return rc_ttf_u16(data, offset) << 16 | rc_ttf_u16(data, offset + 2);
}


// The size bytes from offset, or {0} if data doesn't hold them.
static rc_view_bytes rc_ttf_bytes(rc_view_bytes data, uint32_t offset, uint32_t size)
{
    if (!rc_ttf_has(data, offset, size)) {
        return (rc_view_bytes) {0};
    }

    return rc_view_bytes_subview(data, offset, offset + size);
}


// Bytes read in order, noting any read past their end.
typedef struct rc_ttf_reader {
    rc_view_bytes bytes;
    uint32_t offset;
    bool overran;
} rc_ttf_reader;


// The next byte, or 0 past the end.
static uint32_t rc_ttf_read_u8(rc_ttf_reader *reader)
{
    uint32_t offset = reader->offset;

    if (!rc_ttf_has(reader->bytes, offset, 1)) {
        reader->overran = true;
        return 0;
    }

    reader->offset = offset + 1;
    return rc_view_bytes_get(reader->bytes, offset);
}


// The next big-endian uint16, or 0 past the end.
static uint32_t rc_ttf_read_u16(rc_ttf_reader *reader)
{
    uint32_t high = rc_ttf_read_u8(reader);
    uint32_t low = rc_ttf_read_u8(reader);

    return high << 8 | low;
}


// The next big-endian int16, or 0 past the end.
static int32_t rc_ttf_read_i16(rc_ttf_reader *reader)
{
    return (int16_t)rc_ttf_read_u16(reader);
}


// The next F2Dot14: a signed fixed-point number with 14 bits after the point.
static float rc_ttf_read_f2dot14(rc_ttf_reader *reader)
{
    return (float)rc_ttf_read_i16(reader) / 16384.0f;
}


// ---- records ----

// Big-endian numbers where the font stores them. They hold only bytes, so they align to a byte,
// and a view of them can start anywhere in a table.
typedef struct rc_ttf_be16 {
    uint8_t bytes[2];
} rc_ttf_be16;

typedef struct rc_ttf_be32 {
    uint8_t bytes[4];
} rc_ttf_be32;

// A group of a format 12 cmap subtable: a range of codepoints mapped to a run of glyphs.
typedef struct rc_ttf_group {
    rc_ttf_be32 first_codepoint;
    rc_ttf_be32 last_codepoint;
    rc_ttf_be32 first_glyph;
} rc_ttf_group;

RC_STATIC_ASSERT(sizeof(rc_ttf_be16) == 2 && alignof(rc_ttf_be16) == 1);
RC_STATIC_ASSERT(sizeof(rc_ttf_group) == 12 && alignof(rc_ttf_group) == 1);

#define RC_ARRAY_TYPE rc_ttf_be16
#define RC_ARRAY_NAME ttf_be16
#include "richc/array.template.h"

#define RC_ARRAY_TYPE rc_ttf_group
#define RC_ARRAY_NAME ttf_group
#include "richc/array.template.h"


// The uint16 number holds, read big-endian.
static uint32_t rc_ttf_be16_value(rc_ttf_be16 number)
{
    return (uint32_t)number.bytes[0] << 8 | number.bytes[1];
}


// The uint32 number holds, read big-endian.
static uint32_t rc_ttf_be32_value(rc_ttf_be32 number)
{
    return (uint32_t)number.bytes[0] << 24 | (uint32_t)number.bytes[1] << 16 | (uint32_t)number.bytes[2] << 8 | number.bytes[3];
}


// bytes as the big-endian uint16s they hold. bytes must hold a whole number of them.
static rc_view_ttf_be16 rc_ttf_bytes_as_be16s(rc_view_bytes bytes)
{
    RC_ASSERT(bytes.num % sizeof(rc_ttf_be16) == 0);

    return rc_view_ttf_be16_from_ptr((const rc_ttf_be16 *)bytes.data, bytes.num / sizeof(rc_ttf_be16));
}


// bytes as the format 12 groups they hold. bytes must hold a whole number of them.
static rc_view_ttf_group rc_ttf_bytes_as_groups(rc_view_bytes bytes)
{
    RC_ASSERT(bytes.num % sizeof(rc_ttf_group) == 0);

    return rc_view_ttf_group_from_ptr((const rc_ttf_group *)bytes.data, bytes.num / sizeof(rc_ttf_group));
}


// uint32_t rc_ttf_lower_bound_be16(rc_view_ttf_be16 view, uint32_t key)
#define RC_LOWER_BOUND_TYPE rc_ttf_be16
#define RC_LOWER_BOUND_NAME rc_ttf_lower_bound_be16
#define RC_LOWER_BOUND_VIEW rc_view_ttf_be16
#define RC_LOWER_BOUND_KEY(number) rc_ttf_be16_value(number)
#define RC_LOWER_BOUND_KEY_TYPE uint32_t
#include "richc/algorithm/lower_bound.template.h"

// uint32_t rc_ttf_lower_bound_group(rc_view_ttf_group view, uint32_t key), by last codepoint
#define RC_LOWER_BOUND_TYPE rc_ttf_group
#define RC_LOWER_BOUND_NAME rc_ttf_lower_bound_group
#define RC_LOWER_BOUND_VIEW rc_view_ttf_group
#define RC_LOWER_BOUND_KEY(group) rc_ttf_be32_value((group).last_codepoint)
#define RC_LOWER_BOUND_KEY_TYPE uint32_t
#include "richc/algorithm/lower_bound.template.h"


// ---- the table directory ----

// The tables a font is read from.
typedef struct rc_ttf_tables {
    rc_view_bytes cmap;
    rc_view_bytes glyf;
    rc_view_bytes head;
    rc_view_bytes hhea;
    rc_view_bytes hmtx;
    rc_view_bytes loca;
    rc_view_bytes maxp;
} rc_ttf_tables;


// True if every table the directory lists lies within data, which holds the directory.
static bool rc_ttf_tables_fit(rc_view_bytes data, uint32_t table_count)
{
    for (uint32_t i = 0; i < table_count; i++) {
        uint32_t record = RC_TTF_DIRECTORY_SIZE + i * RC_TTF_RECORD_SIZE;

        if (!rc_ttf_has(data, rc_ttf_u32(data, record + 8), rc_ttf_u32(data, record + 12))) {
            return false;
        }
    }

    return true;
}


// The table tagged tag, or the invalid {0} if there is none. Every table must fit.
static rc_view_bytes rc_ttf_table(rc_view_bytes data, uint32_t table_count, uint32_t tag)
{
    for (uint32_t i = 0; i < table_count; i++) {
        uint32_t record = RC_TTF_DIRECTORY_SIZE + i * RC_TTF_RECORD_SIZE;

        if (rc_ttf_u32(data, record) == tag) {
            return rc_ttf_bytes(data, rc_ttf_u32(data, record + 8), rc_ttf_u32(data, record + 12));
        }
    }

    return (rc_view_bytes) {0};
}


// The tables of a font whose directory fits.
static rc_ttf_tables rc_ttf_find_tables(rc_view_bytes data, uint32_t table_count)
{
    return (rc_ttf_tables) {
        .cmap = rc_ttf_table(data, table_count, RC_TTF_TAG_CMAP),
        .glyf = rc_ttf_table(data, table_count, RC_TTF_TAG_GLYF),
        .head = rc_ttf_table(data, table_count, RC_TTF_TAG_HEAD),
        .hhea = rc_ttf_table(data, table_count, RC_TTF_TAG_HHEA),
        .hmtx = rc_ttf_table(data, table_count, RC_TTF_TAG_HMTX),
        .loca = rc_ttf_table(data, table_count, RC_TTF_TAG_LOCA),
        .maxp = rc_ttf_table(data, table_count, RC_TTF_TAG_MAXP)
    };
}


// ---- cmap ----

// A Unicode cmap subtable, or why there is none.
typedef struct rc_ttf_cmap_result {
    rc_view_bytes subtable;
    uint8_t format;           // 4 or 12, or 0 for none
    uint8_t error;            // rc_ttf_error
} rc_ttf_cmap_result;


// True if a cmap encoding record's platform and encoding are Unicode: any Unicode platform
// encoding up to the full repertoire, or Windows' BMP or full repertoire.
static bool rc_ttf_is_unicode(uint32_t platform, uint32_t encoding)
{
    if (platform == 0) {
        return encoding <= 4;
    }

    if (platform != 3) {
        return false;
    }

    return encoding == 1 || encoding == 10;
}


// The format 4 subtable at offset in cmap, or {0} if it is too short for its segments. Its length
// field is often wrong in real fonts, so it runs to the end of the cmap, where every read stops.
static rc_ttf_cmap_result rc_ttf_cmap_4(rc_view_bytes cmap, uint32_t offset)
{
    uint32_t segments_x2 = rc_ttf_u16(cmap, offset + 6);

    if (segments_x2 == 0 || segments_x2 % 2 != 0) {
        return (rc_ttf_cmap_result) {0};
    }

    if (!rc_ttf_has(cmap, offset, 16 + 4 * segments_x2)) {
        return (rc_ttf_cmap_result) {0};
    }

    return (rc_ttf_cmap_result) {.subtable = rc_ttf_bytes(cmap, offset, cmap.num - offset), .format = 4};
}


// The format 12 subtable at offset in cmap, or {0} if it has no groups or they don't fit.
static rc_ttf_cmap_result rc_ttf_cmap_12(rc_view_bytes cmap, uint32_t offset)
{
    uint32_t group_count = rc_ttf_u32(cmap, offset + 12);

    if (group_count == 0 || rc_mul_overflows(group_count, 12u)) {
        return (rc_ttf_cmap_result) {0};
    }

    if (rc_add_overflows(group_count * 12, 16u) || !rc_ttf_has(cmap, offset, 16 + group_count * 12)) {
        return (rc_ttf_cmap_result) {0};
    }

    return (rc_ttf_cmap_result) {.subtable = rc_ttf_bytes(cmap, offset, 16 + group_count * 12), .format = 12};
}


// The subtable at offset in cmap, if it is in a format we read, or {0}.
static rc_ttf_cmap_result rc_ttf_subtable(rc_view_bytes cmap, uint32_t offset)
{
    uint32_t format = rc_ttf_u16(cmap, offset);

    if (format == 4) {
        return rc_ttf_cmap_4(cmap, offset);
    }

    if (format == 12) {
        return rc_ttf_cmap_12(cmap, offset);
    }

    return (rc_ttf_cmap_result) {0};
}


// The subtable of the encoding record at record in cmap, if it is Unicode and in a format we
// read, or {0}.
static rc_ttf_cmap_result rc_ttf_unicode_subtable(rc_view_bytes cmap, uint32_t record)
{
    if (!rc_ttf_is_unicode(rc_ttf_u16(cmap, record), rc_ttf_u16(cmap, record + 2))) {
        return (rc_ttf_cmap_result) {0};
    }

    return rc_ttf_subtable(cmap, rc_ttf_u32(cmap, record + 4));
}


// The best Unicode subtable of the record_count encoding records in cmap, which holds them:
// format 12, which reaches past the BMP, before format 4.
static rc_ttf_cmap_result rc_ttf_best_subtable(rc_view_bytes cmap, uint32_t record_count)
{
    rc_ttf_cmap_result best = {.error = RC_TTF_ERROR_NO_UNICODE};

    for (uint32_t i = 0; i < record_count; i++) {
        rc_ttf_cmap_result candidate = rc_ttf_unicode_subtable(cmap, 4 + i * 8);

        if (candidate.format > best.format) {
            best = candidate;
        }
    }

    return best;
}


// The cmap's best Unicode subtable, or why there is none.
static rc_ttf_cmap_result rc_ttf_find_cmap(rc_view_bytes cmap)
{
    uint32_t record_count = rc_ttf_u16(cmap, 2);

    if (!rc_ttf_has(cmap, 4, record_count * 8)) {
        return (rc_ttf_cmap_result) {.error = RC_TTF_ERROR_BAD_TABLE};
    }

    return rc_ttf_best_subtable(cmap, record_count);
}


// The glyph a glyph array entry at gives, moved by delta, or 0 if it gives none.
static uint32_t rc_ttf_glyph_in_array(rc_view_bytes table, uint32_t at, uint32_t delta)
{
    uint32_t glyph = rc_ttf_u16(table, at);

    return glyph == 0 ? 0 : (glyph + delta) & 0xffff;
}


// The glyph for codepoint, steps past start, in segment of a format 4 subtable with
// segments_x2 / 2 segments.
static uint32_t rc_ttf_glyph_by_segment(rc_view_bytes table, uint32_t segments_x2, uint32_t segment, uint32_t codepoint, uint32_t steps)
{
    uint32_t delta = rc_ttf_u16(table, 16 + segments_x2 * 2 + segment * 2);
    uint32_t range_at = 16 + segments_x2 * 3 + segment * 2;
    uint32_t range_offset = rc_ttf_u16(table, range_at);

    if (range_offset == 0) {
        return (codepoint + delta) & 0xffff;
    }

    return rc_ttf_glyph_in_array(table, range_at + range_offset + steps * 2, delta);
}


// The glyph for codepoint in segment of a format 4 subtable with segments_x2 / 2 segments, which
// ends at or after codepoint.
static uint32_t rc_ttf_glyph_in_segment(rc_view_bytes table, uint32_t segments_x2, uint32_t segment, uint32_t codepoint)
{
    uint32_t start = rc_ttf_u16(table, 16 + segments_x2 + segment * 2);

    if (start > codepoint) {
        return 0;
    }

    return rc_ttf_glyph_by_segment(table, segments_x2, segment, codepoint, codepoint - start);
}


// The glyph for codepoint, in the BMP, in a format 4 subtable: segments of codepoints, each mapped
// by a delta or through an array of glyphs.
static uint32_t rc_ttf_glyph_4(rc_view_bytes table, uint32_t codepoint)
{
    uint32_t segments_x2 = rc_ttf_u16(table, 6);
    rc_view_ttf_be16 ends = rc_ttf_bytes_as_be16s(rc_view_bytes_subview(table, 14, 14 + segments_x2));
    uint32_t segment = rc_ttf_lower_bound_be16(ends, codepoint);

    if (segment == ends.num) {
        return 0;
    }

    return rc_ttf_glyph_in_segment(table, segments_x2, segment, codepoint);
}


// first_glyph moved on by steps, or 0 if that overflows.
static uint32_t rc_ttf_glyph_after(uint32_t first_glyph, uint32_t steps)
{
    if (rc_add_overflows(first_glyph, steps)) {
        return 0;
    }

    return first_glyph + steps;
}


// The glyph for codepoint in group, which ends at or after codepoint.
static uint32_t rc_ttf_glyph_in_group(rc_ttf_group group, uint32_t codepoint)
{
    uint32_t start = rc_ttf_be32_value(group.first_codepoint);

    if (start > codepoint) {
        return 0;
    }

    return rc_ttf_glyph_after(rc_ttf_be32_value(group.first_glyph), codepoint - start);
}


// The glyph for codepoint in a format 12 subtable: groups of codepoints mapped to runs of glyphs.
static uint32_t rc_ttf_glyph_12(rc_view_bytes table, uint32_t codepoint)
{
    rc_view_ttf_group groups = rc_ttf_bytes_as_groups(rc_view_bytes_drop_first(table, 16));
    uint32_t group = rc_ttf_lower_bound_group(groups, codepoint);

    if (group == groups.num) {
        return 0;
    }

    return rc_ttf_glyph_in_group(rc_view_ttf_group_get(groups, group), codepoint);
}


// ---- parsing ----

// True if each table every font needs is big enough for its header.
static bool rc_ttf_tables_are_big_enough(rc_ttf_tables tables)
{
    if (tables.head.num < RC_TTF_HEAD_SIZE || tables.maxp.num < RC_TTF_MAXP_SIZE) {
        return false;
    }

    return tables.hhea.num >= RC_TTF_HHEA_SIZE;
}


// True if head's units per em and loca format are ones the format allows.
static bool rc_ttf_head_is_sound(rc_view_bytes head)
{
    uint32_t units_per_em = rc_ttf_u16(head, RC_TTF_HEAD_UNITS_PER_EM);
    int32_t loca_format = rc_ttf_i16(head, RC_TTF_HEAD_LOCA_FORMAT);

    if (units_per_em < RC_TTF_LEAST_UNITS_PER_EM || units_per_em > RC_TTF_MOST_UNITS_PER_EM) {
        return false;
    }

    return loca_format == 0 || loca_format == 1;
}


// The glyphs with an advance of their own, which can't be more than there are glyphs.
static uint32_t rc_ttf_metric_count(rc_ttf_tables tables)
{
    uint32_t glyph_count = rc_ttf_u16(tables.maxp, RC_TTF_MAXP_GLYPH_COUNT);
    uint32_t metric_count = rc_ttf_u16(tables.hhea, RC_TTF_HHEA_METRIC_COUNT);

    return metric_count < glyph_count ? metric_count : glyph_count;
}


// The bytes each entry of loca takes, as head says.
static uint32_t rc_ttf_loca_entry_size(rc_view_bytes head)
{
    return rc_ttf_i16(head, RC_TTF_HEAD_LOCA_FORMAT) == 1 ? 4 : 2;
}


// True if hmtx and loca are big enough for glyph_count glyphs, metric_count of them with metrics
// of their own.
static bool rc_ttf_glyph_tables_fit(rc_ttf_tables tables, uint32_t glyph_count, uint32_t metric_count)
{
    if (tables.hmtx.num < metric_count * 4 + (glyph_count - metric_count) * 2) {
        return false;
    }

    return tables.loca.num >= (glyph_count + 1) * rc_ttf_loca_entry_size(tables.head);
}


// True if the font has glyphs, and hmtx and loca are big enough for them.
static bool rc_ttf_glyphs_fit(rc_ttf_tables tables)
{
    uint32_t glyph_count = rc_ttf_u16(tables.maxp, RC_TTF_MAXP_GLYPH_COUNT);
    uint32_t metric_count = rc_ttf_metric_count(tables);

    if (glyph_count == 0 || metric_count == 0) {
        return false;
    }

    return rc_ttf_glyph_tables_fit(tables, glyph_count, metric_count);
}


// True if tables holds everything a font needs, each big enough for what is read from it.
static bool rc_ttf_tables_are_sound(rc_ttf_tables tables)
{
    if (!rc_ttf_tables_are_big_enough(tables) || !rc_ttf_head_is_sound(tables.head)) {
        return false;
    }

    return rc_ttf_glyphs_fit(tables);
}


// The font from its tables, which are sound, and its cmap subtable.
static rc_ttf rc_ttf_make(rc_ttf_tables tables, rc_ttf_cmap_result cmap)
{
    return (rc_ttf) {
        .cmap = cmap.subtable,
        .loca = tables.loca,
        .glyf = tables.glyf,
        .hmtx = tables.hmtx,
        .glyph_count = rc_ttf_u16(tables.maxp, RC_TTF_MAXP_GLYPH_COUNT),
        .metric_count = rc_ttf_metric_count(tables),
        .units_per_em = (int32_t)rc_ttf_u16(tables.head, RC_TTF_HEAD_UNITS_PER_EM),
        .ascent = rc_ttf_i16(tables.hhea, RC_TTF_HHEA_ASCENT),
        .descent = rc_ttf_i16(tables.hhea, RC_TTF_HHEA_DESCENT),
        .line_gap = rc_ttf_i16(tables.hhea, RC_TTF_HHEA_LINE_GAP),
        .cmap_format = cmap.format,
        .long_offsets = rc_ttf_i16(tables.head, RC_TTF_HEAD_LOCA_FORMAT) == 1
    };
}


// The font from sound tables and the cmap subtable found for it, or why there is none.
static rc_ttf_result rc_ttf_with_cmap(rc_ttf_tables tables, rc_ttf_cmap_result cmap)
{
    if (cmap.error != RC_TTF_ERROR_NONE) {
        return (rc_ttf_result) {.error = cmap.error};
    }

    return (rc_ttf_result) {.ttf = rc_ttf_make(tables, cmap)};
}


// The font from tables, or why it can't be read.
static rc_ttf_result rc_ttf_from_tables(rc_ttf_tables tables)
{
    if (!rc_view_bytes_is_valid(tables.glyf)) {
        return (rc_ttf_result) {.error = RC_TTF_ERROR_NOT_TRUETYPE};
    }

    if (!rc_ttf_tables_are_sound(tables)) {
        return (rc_ttf_result) {.error = RC_TTF_ERROR_BAD_TABLE};
    }

    return rc_ttf_with_cmap(tables, rc_ttf_find_cmap(tables.cmap));
}


// The font from data, which is a TrueType font as far as its version says, or why it can't be read.
static rc_ttf_result rc_ttf_parse_directory(rc_view_bytes data)
{
    uint32_t table_count = rc_ttf_u16(data, 4);

    if (!rc_ttf_has(data, 0, RC_TTF_DIRECTORY_SIZE + table_count * RC_TTF_RECORD_SIZE)) {
        return (rc_ttf_result) {.error = RC_TTF_ERROR_TRUNCATED};
    }

    if (!rc_ttf_tables_fit(data, table_count)) {
        return (rc_ttf_result) {.error = RC_TTF_ERROR_TRUNCATED};
    }

    return rc_ttf_from_tables(rc_ttf_find_tables(data, table_count));
}


rc_ttf_result rc_ttf_parse(rc_view_bytes data)
{
    uint32_t version = rc_ttf_u32(data, 0);

    if (version != RC_TTF_VERSION_TRUETYPE && version != RC_TTF_VERSION_APPLE) {
        return (rc_ttf_result) {.error = RC_TTF_ERROR_NOT_TRUETYPE};
    }

    return rc_ttf_parse_directory(data);
}


// The glyph the cmap maps codepoint to, which may not exist.
static uint32_t rc_ttf_cmap_glyph(const rc_ttf *ttf, uint32_t codepoint)
{
    if (ttf->cmap_format == 12) {
        return rc_ttf_glyph_12(ttf->cmap, codepoint);
    }

    if (codepoint > 0xffff) {
        return 0;
    }

    return rc_ttf_glyph_4(ttf->cmap, codepoint);
}


uint32_t rc_ttf_glyph(const rc_ttf *ttf, uint32_t codepoint)
{
    uint32_t glyph = rc_ttf_cmap_glyph(ttf, codepoint);

    return glyph < ttf->glyph_count ? glyph : 0;
}


int32_t rc_ttf_advance(const rc_ttf *ttf, uint32_t glyph)
{
    uint32_t metric = glyph < ttf->metric_count ? glyph : ttf->metric_count - 1;

    RC_ASSERT(glyph < ttf->glyph_count);

    return (int32_t)rc_ttf_u16(ttf->hmtx, metric * 4);
}


// The space glyph leaves between the pen and its left edge. Glyphs past those with metrics of
// their own keep only this, after the shared advance.
static int32_t rc_ttf_left_side_bearing(const rc_ttf *ttf, uint32_t glyph)
{
    if (glyph < ttf->metric_count) {
        return rc_ttf_i16(ttf->hmtx, glyph * 4 + 2);
    }

    return rc_ttf_i16(ttf->hmtx, ttf->metric_count * 4 + (glyph - ttf->metric_count) * 2);
}


// ---- glyphs ----

// The bytes of a glyph, or why they can't be read.
typedef struct rc_ttf_glyph_result {
    rc_view_bytes bytes;      // empty for a glyph with no outline
    uint8_t error;            // rc_ttf_error
} rc_ttf_glyph_result;


// Where loca puts glyph's bytes in glyf: the start of glyph's, or the end of the one before.
static uint32_t rc_ttf_location(const rc_ttf *ttf, uint32_t glyph)
{
    if (ttf->long_offsets) {
        return rc_ttf_u32(ttf->loca, glyph * 4);
    }

    return rc_ttf_u16(ttf->loca, glyph * 2) * 2;
}


// The bytes of glyph, checked to hold at least a glyph header if they hold anything.
static rc_ttf_glyph_result rc_ttf_glyph_bytes(const rc_ttf *ttf, uint32_t glyph)
{
    uint32_t start = rc_ttf_location(ttf, glyph);
    uint32_t end = rc_ttf_location(ttf, glyph + 1);

    if (glyph >= ttf->glyph_count || start > end) {
        return (rc_ttf_glyph_result) {.error = RC_TTF_ERROR_BAD_GLYPH};
    }

    if (end > ttf->glyf.num) {
        return (rc_ttf_glyph_result) {.error = RC_TTF_ERROR_BAD_GLYPH};
    }

    if (start != end && end - start < RC_TTF_GLYPH_HEADER_SIZE) {
        return (rc_ttf_glyph_result) {.error = RC_TTF_ERROR_BAD_GLYPH};
    }

    return (rc_ttf_glyph_result) {.bytes = rc_view_bytes_subview(ttf->glyf, start, end)};
}


// ---- simple glyphs ----

// A point of a simple glyph, in font units.
typedef struct rc_ttf_point {
    int32_t x;
    int32_t y;
    bool on_curve;
} rc_ttf_point;

#define RC_ARRAY_TYPE rc_ttf_point
#define RC_ARRAY_NAME ttf_point
#include "richc/array.template.h"

typedef struct rc_ttf_points_result {
    rc_view_ttf_point points;
    rc_view_ttf_be16 contour_ends;   // each contour's last point, rising
    uint8_t error;                   // rc_ttf_error
} rc_ttf_points_result;


// True if each of contour_ends is past the one before.
static bool rc_ttf_ends_rise(rc_view_ttf_be16 contour_ends)
{
    for (uint32_t i = 1; i < contour_ends.num; i++) {
        uint32_t end = rc_ttf_be16_value(rc_view_ttf_be16_get(contour_ends, i));

        if (end <= rc_ttf_be16_value(rc_view_ttf_be16_get(contour_ends, i - 1))) {
            return false;
        }
    }

    return true;
}


// The flags of point_count points, read into arena with their repeats expanded. The format leaves
// each field to its own pass: every flag, then every x, then every y.
static rc_view_bytes rc_ttf_read_flags(rc_ttf_reader *reader, uint32_t point_count, rc_arena *arena)
{
    rc_span_bytes flags = rc_span_bytes_make(point_count, arena);
    uint32_t i = 0;

    while (i < point_count) {
        uint32_t point_flags = rc_ttf_read_u8(reader);
        uint32_t repeats = (point_flags & RC_TTF_REPEAT) ? rc_ttf_read_u8(reader) : 0;

        for (uint32_t copy = 0; copy <= repeats && i < point_count; copy++) {
            rc_span_bytes_set(flags, i, (uint8_t)point_flags);
            i++;
        }
    }

    return flags.view;
}


// The bytes one coordinate takes under its point's flags: short_flag is the flag for a byte, and
// same_or_positive, without it, means none at all.
static uint32_t rc_ttf_delta_size(uint32_t flags, uint32_t short_flag, uint32_t same_or_positive)
{
    if (flags & short_flag) {
        return 1;
    }

    return (flags & same_or_positive) ? 0 : 2;
}


// The bytes every point's coordinate on one axis takes, under each point's flags.
static uint32_t rc_ttf_axis_size(rc_view_bytes flags, uint32_t short_flag, uint32_t same_or_positive)
{
    uint32_t size = 0;

    for (uint32_t i = 0; i < flags.num; i++) {
        size += rc_ttf_delta_size(rc_view_bytes_get(flags, i), short_flag, same_or_positive);
    }

    return size;
}


// How far one coordinate moves from the last, read as its point's flags say: in a byte, signed by
// same_or_positive, in a word, or with no bytes, not at all.
static int32_t rc_ttf_read_delta(rc_ttf_reader *reader, uint32_t flags, uint32_t short_flag, uint32_t same_or_positive)
{
    uint32_t size = rc_ttf_delta_size(flags, short_flag, same_or_positive);

    if (size == 1) {
        int32_t value = (int32_t)rc_ttf_read_u8(reader);

        return (flags & same_or_positive) ? value : -value;
    }

    return size == 2 ? rc_ttf_read_i16(reader) : 0;
}


// The points of a glyph with flags, decoded into arena from xs at x_offset and ys at y_offset,
// which glyph must hold. A sum of 65536 deltas from -32768 to 32767 fits in an int32_t.
static rc_view_ttf_point rc_ttf_read_points(rc_view_bytes glyph, rc_view_bytes flags, uint32_t x_offset, uint32_t y_offset, rc_arena *arena)
{
    rc_span_ttf_point points = rc_span_ttf_point_make(flags.num, arena);
    rc_ttf_reader xs = {.bytes = glyph, .offset = x_offset};
    rc_ttf_reader ys = {.bytes = glyph, .offset = y_offset};
    int32_t x = 0;
    int32_t y = 0;

    for (uint32_t i = 0; i < flags.num; i++) {
        uint32_t point_flags = rc_view_bytes_get(flags, i);

        x += rc_ttf_read_delta(&xs, point_flags, RC_TTF_X_SHORT, RC_TTF_X_SAME_OR_POSITIVE);
        y += rc_ttf_read_delta(&ys, point_flags, RC_TTF_Y_SHORT, RC_TTF_Y_SAME_OR_POSITIVE);
        rc_span_ttf_point_set(points, i, (rc_ttf_point) {.x = x, .y = y, .on_curve = (point_flags & RC_TTF_ON_CURVE) != 0});
    }

    RC_ASSERT(!xs.overran && !ys.overran);
    return points.view;
}


// The points of a glyph whose contours end at contour_ends, with flags, and coordinates from
// x_offset, decoded into arena, if the glyph holds every coordinate.
static rc_ttf_points_result rc_ttf_points_from_flags(rc_view_bytes glyph, rc_view_ttf_be16 contour_ends, rc_view_bytes flags,
                                                     uint32_t x_offset, rc_arena *arena)
{
    uint32_t x_size = rc_ttf_axis_size(flags, RC_TTF_X_SHORT, RC_TTF_X_SAME_OR_POSITIVE);
    uint32_t y_size = rc_ttf_axis_size(flags, RC_TTF_Y_SHORT, RC_TTF_Y_SAME_OR_POSITIVE);

    if (!rc_ttf_has(glyph, x_offset, x_size + y_size)) {
        return (rc_ttf_points_result) {.error = RC_TTF_ERROR_BAD_GLYPH};
    }

    return (rc_ttf_points_result) {
        .points = rc_ttf_read_points(glyph, flags, x_offset, x_offset + x_size, arena),
        .contour_ends = contour_ends
    };
}


// The points of a glyph whose contours end at contour_ends, which rise, decoded into arena along
// with their flags.
static rc_ttf_points_result rc_ttf_decode_points(rc_view_bytes glyph, rc_view_ttf_be16 contour_ends, rc_arena *arena)
{
    uint32_t instruction_size_at = RC_TTF_GLYPH_HEADER_SIZE + contour_ends.num * 2;
    uint32_t point_count = rc_ttf_be16_value(rc_view_ttf_be16_get(contour_ends, contour_ends.num - 1)) + 1;
    rc_ttf_reader reader = {.bytes = glyph, .offset = instruction_size_at + 2 + rc_ttf_u16(glyph, instruction_size_at)};
    rc_view_bytes flags = rc_ttf_read_flags(&reader, point_count, arena);

    if (reader.overran) {
        return (rc_ttf_points_result) {.error = RC_TTF_ERROR_BAD_GLYPH};
    }

    return rc_ttf_points_from_flags(glyph, contour_ends, flags, reader.offset, arena);
}


// The points of a glyph whose contours end at contour_ends, decoded into arena, if the ends rise.
static rc_ttf_points_result rc_ttf_points_if_ends_rise(rc_view_bytes glyph, rc_view_ttf_be16 contour_ends, rc_arena *arena)
{
    if (!rc_ttf_ends_rise(contour_ends)) {
        return (rc_ttf_points_result) {.error = RC_TTF_ERROR_BAD_GLYPH};
    }

    return rc_ttf_decode_points(glyph, contour_ends, arena);
}


// The last point of each of a simple glyph's contour_count contours, which glyph must hold.
static rc_view_ttf_be16 rc_ttf_contour_ends(rc_view_bytes glyph, uint32_t contour_count)
{
    return rc_ttf_bytes_as_be16s(rc_view_bytes_subview(glyph, RC_TTF_GLYPH_HEADER_SIZE, RC_TTF_GLYPH_HEADER_SIZE + contour_count * 2));
}


// The points of a simple glyph with contour_count contours, decoded into arena, if the glyph
// holds their ends and the size of its instructions.
static rc_ttf_points_result rc_ttf_contour_points(rc_view_bytes glyph, uint32_t contour_count, rc_arena *arena)
{
    uint32_t instruction_size_at = RC_TTF_GLYPH_HEADER_SIZE + contour_count * 2;

    if (!rc_ttf_has(glyph, instruction_size_at, 2)) {
        return (rc_ttf_points_result) {.error = RC_TTF_ERROR_BAD_GLYPH};
    }

    return rc_ttf_points_if_ends_rise(glyph, rc_ttf_contour_ends(glyph, contour_count), arena);
}


// The points of a glyph's bytes, a simple glyph or one with no outline, decoded into arena.
static rc_ttf_points_result rc_ttf_simple_points(rc_view_bytes glyph, rc_arena *arena)
{
    int32_t contour_count = rc_ttf_i16(glyph, 0);

    if (contour_count < 0) {
        return (rc_ttf_points_result) {.error = RC_TTF_ERROR_BAD_GLYPH};
    }

    if (contour_count == 0) {
        return (rc_ttf_points_result) {0};
    }

    return rc_ttf_contour_points(glyph, (uint32_t)contour_count, arena);
}


// The points of glyph, a simple glyph or one with no outline, decoded into arena.
static rc_ttf_points_result rc_ttf_points(const rc_ttf *ttf, uint32_t glyph, rc_arena *arena)
{
    rc_ttf_glyph_result bytes = rc_ttf_glyph_bytes(ttf, glyph);

    if (bytes.error != RC_TTF_ERROR_NONE) {
        return (rc_ttf_points_result) {.error = bytes.error};
    }

    return rc_ttf_simple_points(bytes.bytes, arena);
}


// Point i of points, under transform.
static rc_vec2f rc_ttf_position(rc_view_ttf_point points, uint32_t i, rc_mat23f transform)
{
    rc_ttf_point point = rc_view_ttf_point_get(points, i);

    return rc_mat23f_vec2f_mul(transform, rc_vec2f_make((float)point.x, (float)point.y));
}


// ---- composites ----

// One component of a composite, as read.
typedef struct rc_ttf_component {
    uint32_t flags;
    uint32_t glyph;
    rc_vec2f offset;            // where it goes, if placed by an offset
    uint32_t composite_point;   // if placed by matching points: the composite's point,
    uint32_t component_point;   // and the component's own, which goes onto it
    rc_mat22f linear;
} rc_ttf_component;


// A component's argument: a byte or a word, signed for an offset and unsigned for a point.
static int32_t rc_ttf_read_argument(rc_ttf_reader *reader, uint32_t flags)
{
    bool is_offset = (flags & RC_TTF_ARGS_ARE_OFFSETS) != 0;

    if (flags & RC_TTF_ARGS_ARE_WORDS) {
        return is_offset ? rc_ttf_read_i16(reader) : (int32_t)rc_ttf_read_u16(reader);
    }

    return is_offset ? (int8_t)rc_ttf_read_u8(reader) : (int32_t)rc_ttf_read_u8(reader);
}


// A component's linear map: one scale, a scale for each axis, a full two by two, or none.
static rc_mat22f rc_ttf_read_linear(rc_ttf_reader *reader, uint32_t flags)
{
    if (flags & RC_TTF_HAS_SCALE) {
        float scale = rc_ttf_read_f2dot14(reader);

        return rc_mat22f_make(rc_vec2f_make(scale, 0.0f), rc_vec2f_make(0.0f, scale));
    }

    if (flags & RC_TTF_HAS_XY_SCALE) {
        float x_scale = rc_ttf_read_f2dot14(reader);
        float y_scale = rc_ttf_read_f2dot14(reader);

        return rc_mat22f_make(rc_vec2f_make(x_scale, 0.0f), rc_vec2f_make(0.0f, y_scale));
    }

    if (flags & RC_TTF_HAS_TWO_BY_TWO) {
        float xx = rc_ttf_read_f2dot14(reader);
        float xy = rc_ttf_read_f2dot14(reader);
        float yx = rc_ttf_read_f2dot14(reader);
        float yy = rc_ttf_read_f2dot14(reader);

        return rc_mat22f_make(rc_vec2f_make(xx, xy), rc_vec2f_make(yx, yy));
    }

    return rc_mat22f_make_identity();
}


// offset scaled along each axis by how far linear stretches that axis, as Apple's and FreeType's
// readers scale it: never mirrored or turned.
static rc_vec2f rc_ttf_scaled_offset(rc_vec2f offset, rc_mat22f linear)
{
    float x_scale = rc_sqrt(linear.cx.x * linear.cx.x + linear.cy.x * linear.cy.x);
    float y_scale = rc_sqrt(linear.cx.y * linear.cx.y + linear.cy.y * linear.cy.y);

    return rc_vec2f_make(offset.x * x_scale, offset.y * y_scale);
}


// A component's offset (x, y), scaled with it if the font asks.
static rc_vec2f rc_ttf_offset(uint32_t flags, int32_t x, int32_t y, rc_mat22f linear)
{
    rc_vec2f offset = rc_vec2f_make((float)x, (float)y);

    if ((flags & RC_TTF_SCALED_OFFSET) == 0 || (flags & RC_TTF_UNSCALED_OFFSET) != 0) {
        return offset;
    }

    return rc_ttf_scaled_offset(offset, linear);
}


// The next component.
static rc_ttf_component rc_ttf_read_component(rc_ttf_reader *reader)
{
    uint32_t flags = rc_ttf_read_u16(reader);
    uint32_t glyph = rc_ttf_read_u16(reader);
    int32_t first = rc_ttf_read_argument(reader, flags);
    int32_t second = rc_ttf_read_argument(reader, flags);
    rc_mat22f linear = rc_ttf_read_linear(reader, flags);
    bool by_offset = (flags & RC_TTF_ARGS_ARE_OFFSETS) != 0;

    return (rc_ttf_component) {
        .flags = flags,
        .glyph = glyph,
        .offset = by_offset ? rc_ttf_offset(flags, first, second, linear) : rc_vec2f_make_zero(),
        .composite_point = by_offset ? 0 : (uint32_t)first,
        .component_point = by_offset ? 0 : (uint32_t)second,
        .linear = linear
    };
}


// A point of a composite, or why it can't be found.
typedef struct rc_ttf_point_result {
    rc_vec2f point;
    uint8_t error;            // rc_ttf_error
} rc_ttf_point_result;


// The point at index among the points of parts, each under its transform, counting through the
// parts in order.
static rc_ttf_point_result rc_ttf_point_at(const rc_ttf *ttf, rc_view_ttf_part parts, uint32_t index, rc_arena scratch)
{
    uint32_t remaining = index;

    for (uint32_t i = 0; i < parts.num; i++) {
        rc_arena_mark mark = rc_arena_save(&scratch);
        rc_ttf_part part = rc_view_ttf_part_get(parts, i);
        rc_ttf_points_result points = rc_ttf_points(ttf, part.glyph, &scratch);

        if (points.error != RC_TTF_ERROR_NONE) {
            return (rc_ttf_point_result) {.error = points.error};
        }

        if (remaining < points.points.num) {
            return (rc_ttf_point_result) {.point = rc_ttf_position(points.points, remaining, part.transform)};
        }

        remaining -= points.points.num;
        rc_arena_restore(&scratch, mark);
    }

    return (rc_ttf_point_result) {.error = RC_TTF_ERROR_BAD_GLYPH};
}


// The parts of a glyph being flattened so far, and how many more components may be read.
typedef struct rc_ttf_flattened {
    rc_array_ttf_part parts;
    uint32_t components_left;
} rc_ttf_flattened;


// Shift each of parts by move, keeping its linear map.
static void rc_ttf_move_parts(rc_span_ttf_part parts, rc_vec2f move)
{
    for (uint32_t i = 0; i < parts.num; i++) {
        rc_ttf_part *part = rc_span_ttf_part_at(parts, i);

        part->transform.trans = rc_vec2f_add(part->transform.trans, move);
    }
}


// Move a component's parts so that their point component_point lands on target.
static uint8_t rc_ttf_move_onto(const rc_ttf *ttf, rc_span_ttf_part parts, rc_vec2f target, uint32_t component_point, rc_arena scratch)
{
    rc_ttf_point_result source = rc_ttf_point_at(ttf, parts.view, component_point, scratch);

    if (source.error != RC_TTF_ERROR_NONE) {
        return source.error;
    }

    rc_ttf_move_parts(parts, rc_vec2f_sub(target, source.point));
    return RC_TTF_ERROR_NONE;
}


// Move a component's parts, from first on, so that its point lands on the composite's, among the
// composite's parts from composite_first up to first.
static uint8_t rc_ttf_match(const rc_ttf *ttf, rc_span_ttf_part parts, uint32_t composite_first, uint32_t first, rc_ttf_component component,
                            rc_arena scratch)
{
    rc_view_ttf_part composite = rc_view_ttf_part_subview(parts.view, composite_first, first);
    rc_ttf_point_result target = rc_ttf_point_at(ttf, composite, component.composite_point, scratch);

    if (target.error != RC_TTF_ERROR_NONE) {
        return target.error;
    }

    return rc_ttf_move_onto(ttf, rc_span_ttf_part_drop_first(parts, first), target.point, component.component_point, scratch);
}


static uint8_t rc_ttf_flatten(const rc_ttf *ttf, rc_ttf_flattened *flattened, uint32_t glyph, rc_mat23f transform, uint32_t depth,
                              rc_arena *arena, rc_arena scratch);


// Flatten one component of a composite under transform.
// The composite's parts so far start at composite_first.
static uint8_t rc_ttf_place(const rc_ttf *ttf, rc_ttf_flattened *flattened, rc_ttf_component component, rc_mat23f transform, uint32_t depth,
                            uint32_t composite_first, rc_arena *arena, rc_arena scratch)
{
    uint32_t first = flattened->parts.num;
    rc_mat23f placement = rc_mat23f_mul(transform, rc_mat23f_make(component.linear, component.offset));
    uint8_t error = rc_ttf_flatten(ttf, flattened, component.glyph, placement, depth + 1, arena, scratch);

    if (error != RC_TTF_ERROR_NONE || (component.flags & RC_TTF_ARGS_ARE_OFFSETS)) {
        return error;
    }

    return rc_ttf_match(ttf, flattened->parts.span, composite_first, first, component, scratch);
}


// True if a component read in full may be placed, counting it against the limit.
static bool rc_ttf_take_component(rc_ttf_flattened *flattened, const rc_ttf_reader *reader)
{
    if (reader->overran || flattened->components_left == 0) {
        return false;
    }

    flattened->components_left--;
    return true;
}


// Flatten each component of a composite, whose bytes are glyph, under transform.
static uint8_t rc_ttf_flatten_composite(const rc_ttf *ttf, rc_ttf_flattened *flattened, rc_view_bytes glyph, rc_mat23f transform,
                                        uint32_t depth, rc_arena *arena, rc_arena scratch)
{
    rc_ttf_reader reader = {.bytes = glyph, .offset = RC_TTF_GLYPH_HEADER_SIZE};
    uint32_t composite_first = flattened->parts.num;
    bool more = true;

    while (more) {
        rc_ttf_component component = rc_ttf_read_component(&reader);
        bool may_place = rc_ttf_take_component(flattened, &reader);
        uint8_t error = may_place ? rc_ttf_place(ttf, flattened, component, transform, depth, composite_first, arena, scratch)
                                  : RC_TTF_ERROR_BAD_GLYPH;

        if (error != RC_TTF_ERROR_NONE) {
            return error;
        }

        more = (component.flags & RC_TTF_MORE_COMPONENTS) != 0;
    }

    return RC_TTF_ERROR_NONE;
}


// Add glyph, a simple glyph, under transform, unless there are as many parts as there may be.
static uint8_t rc_ttf_add_part(rc_ttf_flattened *flattened, uint32_t glyph, rc_mat23f transform, rc_arena *arena)
{
    if (flattened->parts.num >= RC_TTF_MAX_PARTS) {
        return RC_TTF_ERROR_BAD_GLYPH;
    }

    rc_array_ttf_part_push(&flattened->parts, (rc_ttf_part) {.glyph = glyph, .transform = transform}, arena);
    return RC_TTF_ERROR_NONE;
}


// Add the parts of glyph, whose bytes are bytes, at depth composites deep, under transform.
static uint8_t rc_ttf_flatten_bytes(const rc_ttf *ttf, rc_ttf_flattened *flattened, uint32_t glyph, rc_view_bytes bytes,
                                    rc_mat23f transform, uint32_t depth, rc_arena *arena, rc_arena scratch)
{
    int32_t contour_count = rc_ttf_i16(bytes, 0);

    if (contour_count == 0) {
        return RC_TTF_ERROR_NONE;
    }

    if (contour_count > 0) {
        return rc_ttf_add_part(flattened, glyph, transform, arena);
    }

    if (depth > RC_TTF_MAX_DEPTH) {
        return RC_TTF_ERROR_BAD_GLYPH;
    }

    return rc_ttf_flatten_composite(ttf, flattened, bytes, transform, depth, arena, scratch);
}


// Add the parts of glyph, at depth composites deep, under transform.
static uint8_t rc_ttf_flatten(const rc_ttf *ttf, rc_ttf_flattened *flattened, uint32_t glyph, rc_mat23f transform, uint32_t depth,
                              rc_arena *arena, rc_arena scratch)
{
    rc_ttf_glyph_result bytes = rc_ttf_glyph_bytes(ttf, glyph);

    if (bytes.error != RC_TTF_ERROR_NONE) {
        return bytes.error;
    }

    return rc_ttf_flatten_bytes(ttf, flattened, glyph, bytes.bytes, transform, depth, arena, scratch);
}


// How far across the font's metrics move glyph, whose bytes are bytes, from where its outline
// has it: its left side bearing less its left edge. Most fonts make the two the same.
static float rc_ttf_bearing_shift(const rc_ttf *ttf, uint32_t glyph, rc_view_bytes bytes)
{
    return (float)(rc_ttf_left_side_bearing(ttf, glyph) - rc_ttf_i16(bytes, RC_TTF_GLYPH_X_MIN));
}


// Where the font's metrics put glyph from the pen.
static rc_mat23f rc_ttf_placement(const rc_ttf *ttf, uint32_t glyph)
{
    rc_ttf_glyph_result bytes = rc_ttf_glyph_bytes(ttf, glyph);

    if (bytes.error != RC_TTF_ERROR_NONE) {
        return rc_mat23f_make_identity();
    }

    return rc_mat23f_make_translation(rc_vec2f_make(rc_ttf_bearing_shift(ttf, glyph, bytes.bytes), 0.0f));
}


// rc_ttf_parts, once its arguments are checked.
static rc_ttf_parts_result rc_ttf_flatten_glyph(const rc_ttf *ttf, uint32_t glyph, rc_arena *arena, rc_arena scratch)
{
    rc_arena_mark mark = rc_arena_save(arena);
    rc_ttf_flattened flattened = {
        .parts = rc_array_ttf_part_make(RC_TTF_MAX_PARTS, arena),
        .components_left = RC_TTF_MAX_COMPONENTS
    };
    uint8_t error = rc_ttf_flatten(ttf, &flattened, glyph, rc_ttf_placement(ttf, glyph), 1, arena, scratch);

    if (error != RC_TTF_ERROR_NONE) {
        rc_arena_restore(arena, mark);
        return (rc_ttf_parts_result) {.error = error};
    }

    return (rc_ttf_parts_result) {.parts = flattened.parts.view};
}


rc_ttf_parts_result rc_ttf_parts(const rc_ttf *ttf, uint32_t glyph, rc_arena *arena, rc_arena scratch)
{
    RC_ASSERT(!rc_arena_is_same(arena, &scratch));

    return rc_ttf_flatten_glyph(ttf, glyph, arena, scratch);
}


// ---- outlines ----

// Where an outline has got to: the last on-curve point, and an off-curve point after it, if any.
typedef struct rc_ttf_pen {
    rc_vec2f at;
    rc_vec2f control;
    bool has_control;
} rc_ttf_pen;


// True if the edge from pen to point would have no extent: a line of no length, or a curve whose
// three points coincide.
static bool rc_ttf_is_degenerate(rc_ttf_pen pen, rc_vec2f point)
{
    if (!rc_vec2f_is_equal(pen.at, point)) {
        return false;
    }

    return !pen.has_control || rc_vec2f_is_equal(pen.control, point);
}


// Add the line or curve from pen to point, unless it has no extent.
static void rc_ttf_add_edge(rc_array_ttf_edge *edges, rc_ttf_pen pen, rc_vec2f point, rc_arena *arena)
{
    if (rc_ttf_is_degenerate(pen, point)) {
        return;
    }

    rc_array_ttf_edge_push(edges, (rc_ttf_edge) {.start = pen.at, .control = pen.control, .end = point, .curved = pen.has_control}, arena);
}


// Two off-curve points in a row: finish the curve at the on-curve point implied midway between
// them, and start the next one there.
static rc_ttf_pen rc_ttf_pen_between(rc_ttf_pen pen, rc_vec2f point, rc_array_ttf_edge *edges, rc_arena *arena)
{
    rc_vec2f middle = rc_vec2f_scalar_mul(rc_vec2f_add(pen.control, point), 0.5f);

    rc_ttf_add_edge(edges, pen, middle, arena);
    return (rc_ttf_pen) {.at = middle, .control = point, .has_control = true};
}


// Move the pen on to point, adding whatever edge that finishes.
static rc_ttf_pen rc_ttf_pen_to(rc_ttf_pen pen, rc_vec2f point, bool on_curve, rc_array_ttf_edge *edges, rc_arena *arena)
{
    if (on_curve) {
        rc_ttf_add_edge(edges, pen, point, arena);
        return (rc_ttf_pen) {.at = point};
    }

    if (!pen.has_control) {
        return (rc_ttf_pen) {.at = pen.at, .control = point, .has_control = true};
    }

    return rc_ttf_pen_between(pen, point, edges, arena);
}


// True if point i of contour is on the curve.
static bool rc_ttf_is_on_curve(rc_view_ttf_point contour, uint32_t i)
{
    return rc_view_ttf_point_get(contour, i).on_curve;
}


// The first on-curve point of contour, or RC_INDEX_NONE.
static uint32_t rc_ttf_first_on_curve(rc_view_ttf_point contour)
{
    for (uint32_t i = 0; i < contour.num; i++) {
        if (rc_ttf_is_on_curve(contour, i)) {
            return i;
        }
    }

    return RC_INDEX_NONE;
}


// Midway between contour's last point and its first, under transform.
static rc_vec2f rc_ttf_midway(rc_view_ttf_point contour, rc_mat23f transform)
{
    rc_vec2f first = rc_ttf_position(contour, 0, transform);
    rc_vec2f last = rc_ttf_position(contour, contour.num - 1, transform);

    return rc_vec2f_scalar_mul(rc_vec2f_add(last, first), 0.5f);
}


// Where contour starts under transform: its first on-curve point, first_on, or for a contour with
// none, midway between its last point and its first.
static rc_vec2f rc_ttf_contour_start(rc_view_ttf_point contour, uint32_t first_on, rc_mat23f transform)
{
    if (first_on == RC_INDEX_NONE) {
        return rc_ttf_midway(contour, transform);
    }

    return rc_ttf_position(contour, first_on, transform);
}


// Add the edges of contour from where it starts, round the points after it and back.
static void rc_ttf_add_contour(rc_array_ttf_edge *edges, rc_view_ttf_point contour, rc_mat23f transform, rc_arena *arena)
{
    uint32_t first_on = rc_ttf_first_on_curve(contour);
    rc_vec2f start = rc_ttf_contour_start(contour, first_on, transform);
    uint32_t next = first_on == RC_INDEX_NONE ? 0 : first_on + 1;
    uint32_t steps = first_on == RC_INDEX_NONE ? contour.num : contour.num - 1;
    rc_ttf_pen pen = {.at = start};

    for (uint32_t i = 0; i < steps; i++) {
        uint32_t index = (next + i) % contour.num;

        pen = rc_ttf_pen_to(pen, rc_ttf_position(contour, index, transform), rc_ttf_is_on_curve(contour, index), edges, arena);
    }

    rc_ttf_add_edge(edges, pen, start, arena);
}


// The box around every point under transform, or {0} if there are none.
static rc_box2f rc_ttf_bounds(rc_view_ttf_point points, rc_mat23f transform)
{
    rc_box2f bounds = {0};

    for (uint32_t i = 0; i < points.num; i++) {
        rc_vec2f position = rc_ttf_position(points, i, transform);

        bounds = i == 0 ? rc_box2f_make(position, position) : rc_box2f_expand(bounds, position);
    }

    return bounds;
}


// The edges of points under transform, contour by contour, each ending at one of contour_ends.
// Each point adds at most one edge, and each contour one more, which is at most twice the points,
// so the edges are allocated once.
static rc_ttf_outline_result rc_ttf_edges(rc_view_ttf_point points, rc_view_ttf_be16 contour_ends, rc_mat23f transform, rc_arena *arena)
{
    rc_array_ttf_edge edges = rc_array_ttf_edge_make(points.num * 2, arena);
    uint32_t contour_start = 0;

    for (uint32_t i = 0; i < contour_ends.num; i++) {
        uint32_t contour_end = rc_ttf_be16_value(rc_view_ttf_be16_get(contour_ends, i)) + 1;

        rc_ttf_add_contour(&edges, rc_view_ttf_point_subview(points, contour_start, contour_end), transform, arena);
        contour_start = contour_end;
    }

    return (rc_ttf_outline_result) {.edges = edges.view, .bounds = rc_ttf_bounds(points, transform)};
}


// rc_ttf_outline, once its arguments are checked.
static rc_ttf_outline_result rc_ttf_outline_of(const rc_ttf *ttf, uint32_t glyph, rc_mat23f transform, rc_arena *arena, rc_arena scratch)
{
    rc_ttf_points_result points = rc_ttf_points(ttf, glyph, &scratch);

    if (points.error != RC_TTF_ERROR_NONE) {
        return (rc_ttf_outline_result) {.error = points.error};
    }

    return rc_ttf_edges(points.points, points.contour_ends, transform, arena);
}


rc_ttf_outline_result rc_ttf_outline(const rc_ttf *ttf, uint32_t glyph, rc_mat23f transform, rc_arena *arena, rc_arena scratch)
{
    RC_ASSERT(!rc_arena_is_same(arena, &scratch));

    return rc_ttf_outline_of(ttf, glyph, transform, arena, scratch);
}
