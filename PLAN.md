# Plan

Where richc_app and lowpoly are heading. Unlike the reference docs, this file
describes things that do not exist yet. Entries move out of here and into the
docs as they land.

## The app and graphics layer

richc_app gives lowpoly a window, input and a GPU API, using only system APIs
(X11, EGL, the browser) and no third-party libraries.

We work top-down: lowpoly's needs decide what richc_app grows next, and each
low-level piece arrives when something above it needs it.

### Decisions

- **The host owns the event loop.** `rc_app_run(&desc)` takes an `rc_app_desc`
  holding the window settings, the callbacks (init, event, frame, deinit) and a
  user pointer passed back to each of them.
  - Natively, `rc_app_run` runs the loop and returns once the window closes.
  - On wasm, it sets things up and returns at once. The page's script then
    calls exported functions for each frame and each event.
  - So app state lives in static storage or an arena, never on the stack of
    the function that calls `rc_app_run`.
  - `rc_app_desc` is where later options go, such as running rendering on its
    own thread natively.
- **The graphics API follows WebGPU's object model**: device, queue, surface,
  command encoders, render passes, pipelines, bind groups and descriptor
  structs. Names follow richc's conventions:
  - `rc_gfx_<object>_make(device, &desc)` to create;
  - `rc_gfx_<object>_<verb>` for operations, such as
    `rc_gfx_command_encoder_begin_render_pass`;
  - `rc_gfx_<object>_release` to destroy.

  Handles are generational, made with `handle.template.h`, so `{0}` is none and
  a handle to a released object is caught. Each one indexes a genpool in the
  backend.
- **Device creation is synchronous on every target.** In the browser, the
  loader script has the context ready before it calls into C.
- **The first backend is OpenGL ES 3.0 / WebGL2**, one C backend for both
  targets. The two APIs are nearly identical and share a shading language
  (GLSL ES 3.00).
  - Natively it calls GL through an EGL context. We declare the GL functions
    and constants we use by hand and load them with `eglGetProcAddress`, so we
    need no loader library and no GLES headers.
  - On wasm each GL call is an import, which `gl.js` forwards to WebGL2. The
    WebGL objects live in JavaScript tables indexed by the integer names C
    uses.
- **The GL backend keeps WebGPU's behaviour.** Encoders record commands and
  `rc_gfx_queue_submit` replays them, so ordering matches WebGPU. Where GL
  differs, the backend emulates WebGPU: 0 to 1 clip-space depth, a y-down
  framebuffer, and bind groups mapped onto buffer bindings and texture units.
- **Later backends sit behind the same API**, with no change to lowpoly:
  WebGPU in the browser, and Vulkan natively.
- **Windowing is X11 through Xlib for now.** It runs under XWayland on a
  Wayland session. EGL also works on Wayland, so a native Wayland backend can
  reuse the GL context code.

### Layout

All paths are under `src/richc/app/`.

| Path | Contents |
|------|----------|
| `include/richc/app/app.h` | `rc_app_desc`, `rc_app_run`, events, key codes |
| `include/richc/gfx/gfx.h` | The GPU API |
| `src/platform/x11/app.c` | `rc_app_run` natively: the Xlib window, its events and the frame loop |
| `src/platform/wasm/app.c`, `app.js` | `rc_app_run` on wasm: canvas, `requestAnimationFrame` loop, input |
| `src/platform/gl_context.h` | Private GL context interface: create, present, look up functions |
| `src/platform/x11/x11.h` | Private: the open X11 window, for the GL context |
| `src/platform/x11/gl_context.c` | EGL on the X11 window |
| `src/platform/wasm/gl_context.c`, `gl.js` | WebGL2 context and GL call forwarding |
| `src/keys.c`, `src/keys.h` | Private: the keycode rules every platform shares |
| `src/platform/win32/app.c`, `src/platform/cocoa/app.c` | Stubs that stop the build, describing how each platform will do the keyboard |
| `test/` | `richc_app_test`, for what needs no window or GPU |
| `tools/serve_site.sh` (repo root) | Serves `build/wasm/site` locally; VS Code's "Lowpoly (wasm) in Chrome" uses it |
| `src/gfx/gl/` | The GL backend: `gfx.c`, plus `gl.h` declaring the GL subset it uses and `gl.c` loading it natively |

Windowing gets its own platform names (`x11`, later `wayland`, `win32`,
`cocoa`) rather than core's `posix`, since macOS is POSIX but not X11. The
JavaScript files sit beside the wasm code they serve, use the import module
name `richc`, and the build copies them into the site.

## Core features the app layer needs

richc_app leans on core for things it does not have yet. Each arrives when the
first thing needs it, and its API is reviewed before it comes over from the old
richc (`~/dev/richc/src/core`).

| Feature | First needed for | In the old richc |
|---------|------------------|------------------|
| Monotonic time | frame timing, once something animates; a frame cap where presenting does not wait | `time.h` |

## Milestone 1: clear the screen

lowpoly opens a window natively, or fills a canvas in the browser. Every frame
it clears to a colour, and space toggles between two colours. Natively, closing
the window exits; in the browser, closing the tab is the end of it.

1. **lowpoly's side first** (done). Write the frame and event code in `editor.c`
   against the API we want, plus draft `app.h` and `gfx.h` holding exactly
   what it uses. Review them before building anything behind them. Until the
   backends existed, `placeholder.c` stood in behind both headers so everything
   linked.
2. **X11 window and events** (done). Open the window, handle the close button
   through `WM_DELETE_WINDOW`, map key codes, and run the native frame loop.
3. **The GL backend, natively** (done). An EGL context on the X11 window, then
   the gfx subset: device, queue, surface (presenting with `eglSwapBuffers`),
   command encoder, a render pass that clears, and submit.
   - Presenting waits for the display, which paces the loop. While the window
     is unmapped, the loop draws nothing and sleeps until an event comes.
   - Where presenting does not wait (Xvfb, or a driver ignoring the swap
     interval), the loop spins. A fallback needs monotonic time.
4. **The same backend on wasm** (done). Canvas setup, the frame loop and key
   events in `app.js`, and `gl.js` forwarding to WebGL2. This puts milestone 1 on
   GitHub Pages.
   - `gfx.c` is shared unchanged: `gl.h` declares the GL functions as imports
     on wasm, and as pointers loaded through EGL natively.
   - The canvas is sized in device pixels for now (see high-DPI below).

### Keyboard input

Three kinds of event, each for its own use (`richc/app/app.h`, `keys.h`):

| Event | Carries | For | Repeats |
|-------|---------|-----|---------|
| `KEY_DOWN`, `KEY_UP` | scancode, keycode, modifiers | controls (by scancode), hotkeys (by keycode) | no: once each per press |
| `KEY_REPEAT` | the same | the few hotkeys that should repeat, such as undo | yes |
| `CHAR` | a character, or an editing key's keycode; modifiers | text fields | yes |

- **Scancodes** say where a key is (USB HID usages, as SDL's). **Keycodes** say
  what it means: the character the key types with no modifiers, lowercased,
  with SDL's adjustments (the number row gives digits; a non-Latin character
  gives the US one), or a named key. The editing keys' keycodes are what char
  events carry for them; the ones macOS has are its function-key code points.
- **Modifiers** come from the platform's own state on each event, including
  the event's own key, so the app never tracks them.
- Every platform gives the same values. Each finds a key's scancode and its
  layout character; the shared `src/keys.c` turns those into the keycode, so
  the rules live in one place and are unit tested (`richc_app_test`).
- On losing focus, every key still down gets its key up.
- X11: scancodes from evdev codes; layout characters from the keysym at level
  0 of the event's group; text through an X input method (setting `LC_CTYPE`
  from the environment if the program left it at "C"), editing keys from the
  keysym; modifiers from the event state and the modifier mapping. Servers
  without detectable auto-repeat are handled by pairing each repeat's release
  with its press.
- Browser: scancodes from `KeyboardEvent.code` (a second table to keep in step
  with the X11 one); layout characters from the keyboard layout map where the
  browser has one (Chromium), otherwise from `KeyboardEvent.key`; text and
  editing keys from `KeyboardEvent.key`.
- Win32 and macOS have stubs that stop the build with an `#error`. Their
  comments map each technique onto the platform: `WM_KEYDOWN` and `WM_CHAR`,
  `ToUnicodeEx`; `NSEvent`, `UCKeyTranslate`, `NSTextInputClient`.
- Not yet: IME composition (Chinese, Japanese, Korean input), which needs
  events for the text being composed and where to show it. Dead keys and
  compose already work, since they arrive as finished characters.

## After milestone 1

What lowpoly needs next sets the order. Likely:

- Window resize and mouse input.
- Buffers, shaders, pipelines and bind groups, for the first mesh. The
  shaders come from richc_shader: see below.
- Textures, then text: see below.
- A WebGPU backend in the browser, and a Vulkan backend natively.
- Rendering on its own thread natively, chosen through `rc_app_desc`.
- Wayland, Windows and macOS.

## Text

Text is drawn from a font atlas: every glyph a program needs, rasterised once
as a signed distance field into one texture, with tables saying where each
character's glyphs are. It is richc_app's own design, not a translation of a
WebGPU sample.

### Decisions

- **One call builds a font.** `rc_font_make(font_data, &desc, arena,
  scratch)` takes the TrueType file's bytes and a desc, and returns the font's
  tables and its atlas image. Reading TrueType and rasterising are
  private to it. The desc holds the size in pixels per em (CSS's font-size),
  16 if 0; the codepoints wanted, ASCII if none; the atlas size, automatic if
  {0}; and the gap between rectangles of the atlas, 2 texels if 0.
  `rc_font_quads` gives a glyph's quads as a view.
- **Everything is chosen up front.** Nothing is added later, so the rectangle
  packer keeps no free list between calls. A codepoint not built, not in the
  font, or whose glyph is malformed, draws as the font's `.notdef` glyph,
  which is always built. If a
  program ever needs more, it builds a whole new font.
- **Codepoints are Unicode's**, as `rc_str_utf8_next` decodes them from UTF-8,
  the only encoding richc supports. The desc lists inclusive ranges, in any
  order and overlapping as they like. Named sets are macros of range
  initialisers, so they combine at compile time: `RC_CODEPOINTS_ASCII`,
  `_LATIN_1`, `_LATIN_9` and `_WINDOWS_1252` to begin with, each the Unicode
  codepoints of the printable characters that encoding has. Latin-9's euro
  sign is U+20AC, not its own byte 0xA4.
- **Each entry ends where the next begins.** The font holds three views,
  each allocated once at its exact size, whose entries hold indices rather
  than views of their own. Each entry finds its end from the next one's
  start, with a sentinel last:
  - runs: a first codepoint and a first glyph, an index into the font's own
    glyphs rather than a TrueType glyph number, so a run covers as many
    codepoints as the next run's first glyph is ahead. Codepoints the font
    lacks are left out, so a run ends at every gap;
  - glyphs: an advance and a first quad, so a glyph's quads run to the next
    glyph's first. Glyph 0 is `.notdef`, and a space has no quads;
  - quads: a box relative to the pen and a rectangle of the atlas.

  `rc_font_find` finds a codepoint's glyph index by binary search over the
  runs, or 0.
- **A composite glyph is drawn as one quad per simple glyph it flattens to.**
  Each reuses that glyph's rectangle of the atlas, so e with an acute accent is
  a quad over e's texels and one over the accent's. A component that is scaled,
  rotated or mirrored gets a rectangle of its own, still as its own quad.
  Blending the quads leaves no seam where components overlap or touch: of
  Roboto's 970 composites drawn as several quads, 108 have parts that do, and
  drawn at 16 and 32 px as the shader will, no pixel well inside any of them
  falls short of full coverage. Components meeting exactly edge to edge would
  show one, at about 75% coverage, but Roboto has none.
- **Everything is in texels**: a texel of the atlas is a pixel at the size the
  font was built for. The font keeps that size, the spread, and the atlas's
  size, which outlives the image, for working out texture coordinates.
  Drawing at another size scales by the drawn size over the built size. The
  pen sits on the baseline with y down; ascent is the distance above the
  baseline, descent below it, and the line gap the extra between lines.
- **Signed distance fields.** The spread is chosen from the size: an eighth of
  it, rounded up to whole texels and never under 2, kept in the font for the
  shader. Each glyph is padded by the spread so its field is fully outside at
  its border. Distances to quadratic curves come from `rc_solve_cubic`, and the
  sign from the nonzero winding rule, counted a row at a time. A texel holds
  127.5 + 127.5 d / spread, rounded half to even and clamped, so the shader
  gets the distance back exactly as (2 v - 1) spread from the value v it
  samples. A spread of the caller's choosing, for outlines and glows, can come
  later without breaking anything.
- **Sharp corners are rounded off.** A single distance per texel, interpolated
  bilinearly, rounds corners off when drawn magnified. The 25° tip of
  the hole in Liberation Sans Narrow's 4 ends 1 to 2 texels short, at every
  size from 32 to 256 px, and exact float distances lose just as much, so the
  rasteriser isn't the cause. Step 8 checks whether it shows at normal font
  sizes, and whether mipmapping or filtering helps. The usual remedy otherwise
  is a multi-channel distance field.
- **Overlapping contours are left alone.** An edge hidden inside another
  contour of the same glyph still counts for the distance, which falls to 0
  along it. Roboto has none; a scan of the installed fonts found only a few
  candidates, not yet looked at.
- **The pen is never snapped.** Advances and offsets are floats, so text sits
  at sub-pixel positions and draws at any scale.
- **The shader works in texels.** It turns the sampled value into a distance
  in texels, then into screen pixels using the screen derivatives of its texel
  coordinates (`fwidth`), which hold under any scale, rotation or perspective.
  The derivative of the sampled value would be zero where the field has
  saturated, and kinked where it ridges.
- **Memory.** Arenas follow lifetimes, and never alias scratch. The tables go
  in `arena`, then the atlas, last of all, and the result holds the arena's
  position before the atlas, so restoring `arena` to it once the texture is
  uploaded drops the atlas and keeps the font. Everything else lives in
  `scratch`: where the TrueType reader and the packer hand back results by
  pointer, they get `&scratch`, with `arena` lent by value as their own
  scratch, the two taking turns. Images, like spans, have no release of their
  own.
- **The atlas size is automatic unless given.** It is the first size that
  fits, from a sequence of powers of two that are square or twice as wide as
  they are tall (256x256, 512x256, 512x512, 1024x512 and so on), up to
  8192x8192, WebGPU's default limit. The first tried is the first big enough
  for the rectangles' total area, and wide and tall enough for each.
- **Rectangle packing is MaxRects with best short side fit**, all at once:
  the sizes are sorted longest side first internally, with the desc's gap
  between rectangles and none at the edges.
- **Glyphs are rasterised on one thread for now.** Each writes only its own
  rectangle of the image, so `rc_task_parallel_for` can take over later.
- **TrueType scope:** `glyf` outlines, both forms of `loca`, `cmap` formats 4
  and 12, and composites, nested and point-matched included. Glyphs sit where
  their left side bearings put them, as FreeType and HarfBuzz place them. No
  hinting, CFF outlines or variable fonts; kerning comes later. Font data is
  untrusted: it is validated, never trusted to be well formed.
- **What the targets need.** WebGPU has no three-byte texture format, so RGB8
  images are widened to RGBA8 before they are uploaded. WebGL2 has no storage
  buffers, so text is instanced quads from a vertex buffer, one instance per
  quad.

### Layout

| Path | Contents |
|------|----------|
| `core: include/richc/rect_pack.h` | Rectangle packing |
| `app: include/richc/image/image.h` | CPU images: R8, RGB8 and RGBA8 |
| `app: include/richc/font/font.h` | `rc_font`: building a font and its atlas, and looking up codepoints |
| `app: src/font/ttf.h` | Private: reading TrueType fonts: tables, `cmap`, composites, outlines |
| `app: src/font/sdf.h` | Private: rasterising one outline as a signed distance field |
| `app: include/richc/gfx/text.h` | Drawing text |

### Steps

The CPU work comes first, tested without a GPU. Each step is followed by an
adversarial review.

1. **Rectangle packing** in core (done).
2. **Images** (done).
3. **Reading TrueType**, tested on Roboto (Apache licensed), on small fonts
   the tests assemble for composites, and on truncated and corrupted fonts
   (done).
4. **Signed distance fields** for one outline, tested on known shapes (done).
5. **The font**: runs, glyphs, quads, composites, packing and rasterising
   (done).
6. **Buffers, shader modules, pipelines, bind groups and draws** in gfx, with
   instanced vertex buffers, proven by translating WebGPU's `helloTriangle`
   and `rotatingCube` samples.
7. **Textures, samplers, `write_texture` and blending**, proven by
   `texturedCube` with a generated image until PNG loading exists.
8. **Drawing text**: a pen with an origin and a scale, line breaks from the
   font's ascent, descent and line gap, and the SDF shader. A demo in lowpoly.
   Rasterising in parallel comes with or after it. Then a look at sharp
   corners in the app: whether their rounding shows at normal font sizes, and
   whether mipmapping or filtering helps.

## Shaders

Shaders are written in WGSL, in `.wgsl` files, and translated by richc's own
translator, the `richc_shader` library in `src/richc/shader/`. It depends only
on core, so it builds anywhere, freestanding wasm included.

- `rc_add_shaders(target file.wgsl ... [TARGETS glsl_es300 glsl_460])` in CMake
  runs the shader tool on each file at build time, for the targets named (all
  of them by default). The program includes `"shaders/file.wgsl.h"`, which
  defines a static `rc_shader_package` called `file_wgsl`. A wasm build makes a
  native copy of the tool first, through ExternalProject.
- A package (`richc/shader/shader.h`) holds the WGSL, each entry point's
  program for each target, and the reflection a backend needs: every binding
  with its type, the stages that use it and a buffer's least size, each
  program's slots (where it finds each binding), and each entry point's vertex
  inputs and fragment outputs.
- `rc_wgsl_translate(source, targets, arena, scratch)` makes a package at run
  time too. Only the package goes in `arena`; everything else comes from
  `scratch`.
- We translate the subset of WGSL our shaders use: vertex and fragment
  shaders, uniform and storage buffers, textures and samplers, and the
  built-in functions that go with them. Anything else, and anything a target
  can't express, is an error, never a quiet mistranslation.
- WebGPU's limits are the checker's: groups 0 to 3, bindings 0 to 999,
  locations 0 to 15. Each entry point must bind each group and binding once.
- WGSL forbids a call that can reach the same memory two ways when either way
  writes it. We forbid it outright, written or not: two pointer arguments into
  the same variable, or a pointer to a private var the callee uses itself.
- An index the checker can't check is clamped in GLSL, as WGSL requires,
  against the count or, for an array sized at run time, its length.

How it fits together, for adding a target (HLSL for a win32 backend, SPIR-V
for Vulkan, MSL for Metal):

- The front end (lexer, parser, checker) knows no target. For each entry point
  the checker records everything it reaches, each thing after what it depends
  on (`rc_wgsl_entry`: structs, globals, functions, resources, texture and
  sampler pairs, and its inputs and outputs flattened into slots).
- `writer.h` is what every text target shares: errors, the polyfills written,
  slots, name escaping, literals, and the type an abstract const takes where
  it is written out. A target adds its own writer beside `glsl*.c`, and a case
  to `rc_package_write` in `package.c`, an `RC_SHADER_TARGET_*`, and its names
  in the tool and `package_c.c`. A binary target such as SPIR-V shares the
  checker's results and `layout.c`, not the text writer.
- Limits that are only a target's belong in its writer, as "can't be written
  in" errors: GLSL refuses textures and samplers as parameters, since it
  combines each texture with its sampler where they are declared.

What the GL backend must do to match:

- Bind each program's slots by name: a combined sampler (`rc_t0_1_s0_2`:
  texture 0/1 with sampler 0/2, or `rc_t0_1` for a texture read without one)
  to a texture unit, and a block (`rc_ubo_0_0`, `rc_ssbo_0_1`) to a buffer
  binding point.
- Vertex inputs are at their locations. Values between the stages are matched
  by name (`rc_var_N`), since GLSL ES 3.00 has no locations for them.
- On GL 4.6, set `glClipControl` for 0 to 1 depth; the GLSL ES 3.00 shaders
  remap depth themselves. Neither flips y: the backend decides how to match
  WebGPU's y-down framebuffer.
- WGSL's flat interpolation takes the first vertex, and GL's the last:
  `glProvokingVertex` on desktop GL, `WEBGL_provoking_vertex` where WebGL2 has
  it.

The tests save every GLSL program they write, from small cases and from a
corpus of whole shaders in `test/data/corpus/`. Where glslang is installed
(`glslang-tools` on Ubuntu), the build compiles each one and fails if any
doesn't compile.

Still to do:

- Compute shaders, workgroup memory, atomics and storage textures.
- Pointers to uniform, storage and workgroup memory.
- Textures and samplers passed to functions in GLSL, which needs specialised
  copies of each function for each pair it is called with.
- HLSL, SPIR-V and MSL, for the win32, Vulkan and Metal backends.

## Open questions

1. **A render thread.** What it means for the callbacks, and for which thread
   owns gfx objects.
2. **High-DPI.** Whether window sizes are in pixels or in points, and how the
   frame callback learns the scale.
