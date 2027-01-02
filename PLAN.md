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
  holding the window settings, the callbacks (init, event, update, render,
  deinit) and a user pointer passed back to each of them.
  - Natively, `rc_app_run` runs the loop and returns once the window closes.
  - On wasm, it sets things up and returns at once. The page's script then
    calls exported functions for each render, update and event.
  - So app state lives in static storage or an arena, never on the stack of
    the function that calls `rc_app_run`.
  - How the callbacks are paced is under
    [The frame loop](#the-frame-loop-and-gfx-text-steps-6-and-7).
- **The graphics API follows WebGPU's object model**: queue, surface, buffers,
  textures, shader modules, pipelines, bind groups, command encoders, render
  passes and descriptor structs. The device is global, as the app and the
  scheduler are: `rc_gfx_init()` makes it and `rc_gfx_deinit()` releases it and
  everything still alive, so no call takes a device. Names follow richc's
  conventions:
  - `rc_gfx_<object>_make(&desc)` to create;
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
  Wayland session. Native Wayland comes later (see After milestone 1), chosen
  at run time in the same build, never as a build of its own; EGL works on
  both, so the GL context code is shared.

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
| `src/loop.c`, `src/loop.h` | Private: the frame loop's timing every platform shares: when frames are due, updates, fixed steps and render's fraction |
| `src/gfx/present.h` | Private: the hook the frame loop calls after render |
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
| Monotonic time (done) | frame timing, once something animates; a frame cap where presenting does not wait | `time.h` |
| `rc_inf_f32()`, `rc_pi_f32()`, and projections for WebGPU's depth | `rotatingCube`: see [step 6](#the-frame-loop-and-gfx-text-steps-6-and-7) | reversed depth only |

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
  keysym; modifiers from the event state and the modifier mapping. An input
  method such as ibus keeps each key event, then hands back those it has no use
  for: what is handed back only types, as the key has been sent already. Servers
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
- Rendering on its own thread, chosen through `rc_app_desc`: natively a
  thread, and in the browser a worker given the canvas with
  `transferControlToOffscreen` (the wasm threads build only).
- **Wayland, where it is available, chosen at run time.** One Linux build has
  both X11 and Wayland: `rc_app_run` uses Wayland when `WAYLAND_DISPLAY` is
  set and its libraries load, and X11 otherwise (XWayland included), with an
  environment variable to force either for testing. So the Wayland libraries
  are loaded with `dlopen` and never linked, and their functions and the
  protocol glue are declared by hand, as `gl.h` declares GL's: no Wayland
  headers or `wayland-scanner` at build time, and a binary that starts where
  Wayland isn't installed. (X11's libraries could go the same way, so a
  Wayland-only system needs no libX11; to decide then.)
  - Behind `rc_app_run`, each windowing platform fills the same private
    interface (open the window, take its events, wait, close), chosen when the
    app starts; the frame loop (`loop.c`), keys (`keys.c`) and the GL backend
    stay shared. EGL's display comes from `eglGetPlatformDisplay` with the
    platform's display, and the window from `wl_egl_window` or the X window.
  - What Wayland needs that X11 doesn't (to check against the protocols when
    it is built): `xdg_shell` toplevels; decorations through
    `xdg-decoration` where the compositor draws them (KDE, wlroots), and drawn
    by the client where it doesn't (GNOME), through `libdecor` or our own;
    `libxkbcommon` for the keymap the compositor sends, with key repeat done
    by the client at the rate it gives; `wl_pointer` axis events for the
    wheel; cursors through `libwayland-cursor`; the configure and ack dance
    for resizes, with no `_NET_WM_SYNC_REQUEST`; frame callbacks for pacing;
    and no `WM_STATE`, so being hidden has to be inferred.
- Windows and macOS. On Windows, `RC_MAIN` defines `WinMain`.
- `RC_MAIN` passing the program's arguments to its function, as `rc_view_str`:
  the command line natively, and the page URL's parameters in the browser.
  lowpoly's entry points (`native/main.c`, `wasm/main.c`) move to `RC_MAIN`
  then, as its native one needs `--test`.
- Timers, for what wakes on its own (a caret's blink): an app starts one, and
  its callback runs when it fires, between frames, and brings a render as
  input does. The loop then says how long until the next is due, natively a
  timed wait on the connection, and on wasm a `setTimeout`.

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
  rasteriser isn't the cause. It doesn't show at normal font sizes
  (step 8e). The usual remedy otherwise is a multi-channel distance field.
- **Overlapping contours are left alone.** An edge hidden inside another
  contour of the same glyph still counts for the distance, which falls to 0
  along it. Roboto has none; a scan of the installed fonts found only a few
  candidates, not yet looked at.
- **The pen is never snapped.** Advances and offsets are floats, so text sits
  at sub-pixel positions and draws at any scale.
- **The shader works in texels.** It turns the sampled value into a distance
  in texels, then into screen pixels using the screen derivatives of its texel
  coordinates, which hold under any scale, rotation or perspective.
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
  4096x4096, the biggest texture gfx allows, which is the limit of WebGPU's
  compatibility mode. The first tried is the first big enough for the
  rectangles' total area, and wide and tall enough for each.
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
   and `rotatingCube` samples. Planned in detail under
   [The frame loop and gfx](#the-frame-loop-and-gfx-text-steps-6-and-7).
7. **Textures, samplers, `write_texture` and blending**, proven by
   `texturedCube` with a generated image until PNG loading exists.
8. **Drawing text**, planned in detail under [Drawing text](#drawing-text-step-8).

### Drawing text (step 8)

`gfx/text.h` does it in two halves, so that the first needs no GPU to test:

- **Layout.** `rc_text_append` turns UTF-8 into quads, in an array the caller
  keeps in an arena. An `rc_text_pen` holds where the text goes, its size,
  colour and thickening, and moves on past each string, so that a line can be
  written in several colours. `rc_text_bounds` measures text, for lining it up.
- **Drawing.** An `rc_text_renderer` holds one font's atlas and a pipeline for
  one target format, and draws an array of quads in one instanced draw.

Decisions:

- **A pen's origin is on the first line's baseline**, as the font's metrics
  are. The top left would be ambiguous, as few glyphs reach it.
- **Colour is given with each quad**, so that strings of different colours
  share a draw. It is linear and not premultiplied; the shader premultiplies
  it, and blending is `ONE`, `ONE_MINUS_SRC_ALPHA`.
- **What a renderer drew is submitted before it draws again**, asserted. Its
  quads go in one buffer, and writes to it happen at once, so a second draw
  before the submit would replace the first one's quads, whichever encoders
  the two are in. The backend counts the recorded uses of each buffer that are
  not yet submitted, and the renderer asserts that its own has none.
- **The shader's pixel size comes from the texel coordinates' derivatives.** It
  is capped at twice the spread, past which distances, stopping at the spread,
  would say that every pixel of a quad was partly covered: it would show
  faintly all over, in text drawn under about 4 pixels per em.
- **Text blends in linear**, like everything else, and **a pen can thicken it**.
  Small text is nearly all edges, and a half covered pixel gives half the light
  but looks much nearer white than black, so dark text on light looks thin.
  Blending text alone in sRGB, as browsers do, makes light and dark equally
  heavy, and was tried, but turns edges between colours muddy: red on green
  goes by way of olive. So `thickening`, from 0 to 1, raises the coverage of
  part covered pixels, and at 1 makes black on white look as it does blended in
  sRGB. It is the caller's to set, as only the caller knows what is behind the
  text, and is kept with each quad, as colour is.
- **No mipmaps.** They average distances, which at a thin stem's middle makes
  it look thinner, or gone. Measured on the CPU against a true rendering, a
  line of text at 12 pixels per em from an atlas built at 64 has an RMS error,
  over the pixels with any ink, of 5.3% without them, and 19.1% with them,
  which leave 73% of the ink. The atlas's own size barely matters once it is 32
  or more, up to the 96 tried, but 16 is too few for the shapes: 12.3% even
  drawn at 16. So a font is best built at 32 or at the biggest size it is
  drawn, if that is more.
- **Roboto is built into richc_app**, in an object of its own, so that only
  programs that call `rc_font_roboto` link it.
- **Not yet:** kerning, wrapping lines to a width, tabs, and text in a pass
  with a depth attachment or under a transform.

Steps, each followed by an adversarial review:

- **8a. The header and a sample** (`examples/text`), before building either
  half.
- **8b. Layout**, and Roboto built in, tested without a GPU.
- **8c. Drawing**: the shader and the renderer, natively and on wasm, with
  pixel tests. The sample joins the build, and as its page has Roboto in it,
  the font's licence is copied into the site that CI publishes.
- **8d. A demo in lowpoly**: a line in the corner of the editor with the
  window's size and how long the last frame took to record and submit. Not the
  time between frames, as the editor sleeps when nothing happens.
- **8e. A look at quality**: thickening and a default font size of 32, both
  decided above, from measuring and looking. Left as they are: one sample a
  pixel, as four gained little that could be seen; and corners, whose rounding
  shows plainly only in text drawn several times bigger than it was built, so
  the answer is to build it bigger. Rasterising glyphs in parallel can wait
  until a font is slow to build: the default takes 2.3 ms on a laptop (Ryzen 7
  5800H), or 7.4 ms with it saving power at 1.4 GHz.

## The frame loop and gfx (text steps 6 and 7)

The aim: a program written against gfx reads almost line for line like the
WebGPU samples (https://webgpu.github.io/webgpu-samples/), with
`device.createRenderPipeline({...})` becoming
`rc_gfx_render_pipeline_make(&(rc_gfx_render_pipeline_desc) {...})`. We design
top down: the samples in C first, then what is behind them.

### The frame loop

The browser's model, everywhere:

```c
typedef struct rc_app_desc {
    rc_str title;
    rc_vec2i size;
    rc_vec2i min_size;
    void *user;
    uint64_t update_interval;   // ns: 0 runs update once before each render

    void (*init)(void *user);
    void (*resize)(void *user, rc_vec2i size);         // once per frame, if the size changed
    rc_app_next (*update)(void *user, uint64_t elapsed);  // the next refresh, or an event
    void (*render)(void *user, rc_vec2i size, float fraction);  // presented when it returns
    void (*deinit)(void *user);

    // A callback per kind of input, as the old richc had: key_down, key_up, key_repeat,
    // char_typed, mouse_down, mouse_up, mouse_move, mouse_wheel, mouse_enter, mouse_leave,
    // focus_gained, focus_lost, shown and hidden
} rc_app_desc;

typedef enum rc_app_next {
    RC_APP_NEXT_REFRESH = 0,  // another frame at the next refresh
    RC_APP_NEXT_EVENT         // sleep until an event
} rc_app_next;

// The window's size in pixels: the canvas's on wasm.
rc_vec2i rc_app_size(void);

// Stop, and have rc_app_run return status natively.
void rc_app_quit(int32_t status);
```

- **There is no present call.** What `render` draws is presented when it
  returns. On every platform the app calls a private gfx hook after `render`,
  which copies the surface texture to the window flipped; natively it then
  calls `eglSwapBuffers`, which waits for the display, and on wasm the browser
  presents when the animation frame callback returns.
- **Nothing asks for a render.** Each update says what comes next if nothing
  happens: `RC_APP_NEXT_REFRESH` renders again at the next refresh (a game,
  the samples, or an editor while something scrolls), and `RC_APP_NEXT_EVENT`
  sleeps until an event (an idle editor). With no `update`, render runs at
  every refresh. Input the app has a callback for, or the window being shown
  or resized, brings a frame at the next refresh (a render, and in lockstep
  an update); several before one refresh share it. Windows and macOS hold up the loop during a resize and only ask
  for paint, which the platform turns into a frame the same way. There are no
  timed sleeps: what wakes on its own (a caret's blink) will be a timer, an
  event with a callback of its own (see After milestone 1).
- **Renders never come faster than the display refreshes.** On wasm,
  animation frames pace them, and each fits the canvas before drawing, so a
  resize while animating draws once a refresh, at the new size; the
  ResizeObserver draws only a canvas resized while the app sleeps. Natively,
  `eglSwapBuffers` waits for vsync,
  which held a steady 60 a second with 1000 mouse moves a second coming in;
  the only slack is a few frames back to back as activity starts after
  idling, while Mesa's queue of swaps fills (the shortest gap measured was
  1.9 ms). Knowing the refresh rate natively would need XRandR or the Present
  extension, which we do without; several monitors at different rates are
  out of scope. The event queue is read only as far as it stood when the
  frame began, so a stream of input cannot starve rendering. A frame that
  presents nothing holds the next back for a refresh at 60 Hz, however much
  input comes. Where presenting doesn't wait at all (Xvfb, or a driver
  ignoring the swap interval), the loop still spins.
- **A frame is `resize`, the updates, then `render`.** `resize` runs at the
  start of the first frame and of each frame whose size differs from the last,
  so however often the size changes between frames, it runs once, just before
  the render it is for. What depends on the size (a depth texture, a
  projection) is made there. Natively a resize, or the window manager's sync
  request, brings a frame at once, so the window is drawn at its new size as
  it changes.
- **Input has a callback per kind**, called as it comes, between frames. The
  platforms pass a private event struct to `loop.c`, which calls the callback
  for its type, so the rules are in one place. Input brings a render only if
  the app has a callback for it, so an idle app stays idle as the mouse passes
  over it; being shown always brings one.
- **`render` is pure with respect to the app's state.** It draws what the
  input callbacks, `resize` and `update` left and changes nothing they read:
  it may run several times between updates, or be skipped while hidden, and
  only update decides when to wake, so nothing would show a change it made.
  What it keeps (uniform buffers it writes, text's vertex buffers) is a cache
  of what it draws; what depends on the window's size is made in `resize`.
  Documented, not enforced: render's `user` is not `const`, as apps keep their
  gfx objects in the same state.
- **`update` runs in one of two ways.** With `update_interval` 0 (lockstep), it
  runs once just before each render, given the time since the last update,
  and render's `fraction` is 1. Otherwise it runs at fixed steps of
  `update_interval`, as many as are due before each render, and `fraction` is
  the time since the last step over the interval, for drawing
  `lerp(previous, current, fraction)`. At fixed steps, the last step's
  answer stands.
  - One update runs before the first render, so render never sees state no
    update has set: in lockstep its `elapsed` is 0, and at fixed steps it is
    one step, drawn with `fraction` 0.
  - Waking from a sleep until an event starts over the same way, so the time
    asleep is never updated. At fixed steps it is a pause: nothing is left
    over from before, and the waking frame's one step can unpause it (a game's
    pause menu costs no renders). Without that one step, a frame within a step
    would run no update, and nothing could say to wake.
  - Updates never cover more than `RC_APP_MAX_CATCH_UP` (a quarter of a
    second) at once. After a stall (a hidden page, a laptop asleep, a
    debugger), fixed steps drop the rest, and lockstep's `elapsed` is
    capped.
- **gfx is used only in `init`, `resize`, `render` and `deinit`.** A render
  thread (later) runs those on it, with input and `update` on the main thread;
  `init` and `deinit` run while nothing else does. The app hands state from
  update to render itself. `rc_app_size` and `rc_app_quit` may be called from
  any callback, so they will be thread-safe.
- **`rc_app_quit` from init** stands in for the samples'
  `quitIfWebGPUNotAvailable`: there is no first render, deinit still runs,
  `rc_gfx_deinit` does nothing without a device, and natively `rc_app_run`
  returns the status.
- **The surface follows the window's size by itself**, as a canvas's texture
  does, so gfx needs no resize event. `render`'s size, or `rc_app_size()`,
  stands in for `canvas.width` and `canvas.height`.
- **The timing is shared code**, a private `loop.c` that each platform drives
  with the clock and the events it sees, so the platforms differ only in how
  they wait. Its unit tests need no window.

### gfx in C

The samples, translated: `src/richc/app/examples/hello_triangle/` and
`rotating_cube/`, written against `gfx.h` and `app.h` before anything behind
them (step 6a). What they show:

- **Arrays in descriptors are inline and fixed-size**, at WebGPU's limits, and
  end at their first empty entry, so `.targets = {{...}}` reads like the JS
  literal and needs no counts. Unlike WebGPU's, they can have no gaps.
- **Zero is WebGPU's default** where it has one: no depth stencil, no
  culling. A field whose WebGPU default is not zero takes zero to mean that
  default too (a write mask of 0 writes everything, a `lod_max_clamp` of 0 is
  32), and says how to get the effect of WebGPU's zero another way
  (`RC_GFX_COLOR_WRITE_NOTHING`, a view with one mip). Where it has none, the
  field is required and a zero enum asserts; load and store ops are the
  exception, defaulting to clear and store.
- **Layouts are always `'auto'`** for now, so there is no `.layout` field; a bind
  group made against `rc_gfx_render_pipeline_bind_group_layout` is used only
  with that pipeline, as WebGPU requires (asserted at draw).
- **Shader modules come from packages.** `.package = &triangle_vert_wgsl`
  stands in for `code: triangleVertWGSL`, and including the generated header
  for the sample's `import`. The entry point name is optional, as in WebGPU.
  WGSL translated at run time could come later as a `.code` field.
- **Texture views are values**, not pooled objects: the texture and its mips.
  `rc_gfx_texture_view_make(rc_gfx_surface_current_texture(), NULL)` runs
  every frame and needs no release.
- **The surface's texture is new each frame**, as a canvas's is: cleared to
  zeros, with a new handle, so a view kept from an earlier frame is caught. On
  GL it is one texture, cleared on its first use in a frame, with its handle's
  generation moved on at present.
- **`rc_gfx_surface_preferred_format()` returns a `uint8_t`**, as descriptors
  hold formats, so passing it on needs no cast.
- **Colour space is WebGPU's**, formats and enums alike: see "Colour space"
  below.
- **`rc_app_quit(1)` after a failed `rc_gfx_init()`** stands in for
  `quitIfWebGPUNotAvailable`.
- **Release destroys at once**, as WebGPU's `destroy` does, not dropping a
  reference as `webgpu.h`'s release does. A shader module may be released once
  its pipeline exists, and bind groups outlive the pipeline whose layout they
  were made against. But a bind group doesn't keep what it binds, nor a command
  buffer anything: release only after the last submit that uses the object,
  which the handle check at replay asserts.
- **WebGPU's validation errors are asserts.**
- Not yet: `mapAsync` and reading back.
- Step 6 makes textures only as render attachments (the depth texture);
  [step 7](#textures-samplers-and-blending-text-step-7) adds the rest.

### Depth

WebGPU fixes clip-space depth to 0 to 1 but leaves which end is near to the
program, through the projection, `depthCompare` and `depthClearValue`. WebGL's
is -1 to 1, which the GLSL ES 3.00 shaders already remap.

- `rc_mat44f_make_perspective(y_fov, aspect, z_near, z_far)` puts near at 0
  and far at 1, for `LESS` and a clear of 1, as the samples (and wgpu-matrix's
  `perspective`) do.
- `rc_mat44f_make_perspective_reversed(...)` puts near at 1 and far at 0, for
  `GREATER` and a clear of 0, as wgpu-matrix's `perspectiveReverseZ`. It keeps
  more precision with a float depth buffer, on backends with native 0 to 1
  depth; the GL ES remap loses that, though the matrix still works.
- `z_far` may be `rc_inf_f32()` in both, replacing `rc_mat44f_make_perspective_inf`.
  The formulas need the limit worked out separately: far / (near - far) is
  NaN at infinity.
- `rc_mat44f_make_ortho` and `_ortho_2d` put near at 0. There is one: reversing
  linear depth gains next to nothing.
- `rc_inf_f32()`, `rc_inf_f64()`, `rc_pi_f32()` and `rc_pi_f64()` are new in
  `richc/math/math.h`. Every float function in core already handles infinity,
  and its tests, which spell it `rc_bitcast_u32(0x7f800000u)`, switch to it.
- All of this goes in BREAKING_CHANGES.md: the old richc's projections were
  all reversed.

### Y down on GL

WebGPU's framebuffer has row 0 at the top; GL's has it at the bottom. All of
the matching is internal, and user code never sees it:

- The GLSL ES 3.00 vertex shaders end with `gl_Position.y = -gl_Position.y`,
  and the backend reverses GL's front face to match. Row 0 in memory is then
  the top, so `gl_FragCoord`, viewports, scissors, `dpdy`, `front_facing` and
  rendered textures all match WebGPU with no uniforms or per-target logic.
- The window's framebuffer would then show upside down, so the surface's
  current texture is a real texture with its own framebuffer, and presenting
  copies it to the window flipped with `glBlitFramebuffer`.
- The copy costs a full-screen read and write each frame (about 8 MB each at
  1920x1080). Measured in step 6c on an integrated Radeon (Cezanne) at
  1920x1080: 0.28 to 0.32 ms natively (glFinish around it), and 0.63 to 0.66
  ms in Chrome through ANGLE's GL backend (a GPU timer query), about 2% and 4%
  of a 60 Hz frame. Flipping costs nothing over a straight copy. Settled: we
  keep it.
- D3D's conventions are WebGPU's, so its HLSL needs neither the flip nor the
  depth remap. Vulkan's clip space is y down: a flip in the shader, or a
  negative viewport height.

### Colour space

The WebGPU spec is the baseline, so gfx has what it has with respect to colour
space, and zero means its defaults:

- **Formats**: `RGBA8_UNORM`, `BGRA8_UNORM`, their sRGB twins
  (`RGBA8_UNORM_SRGB`, `BGRA8_UNORM_SRGB`), and `RGBA16_FLOAT` are those that
  colour space touches. Step 7 adds the other formats. The BC, ETC2 and ASTC
  sRGB formats come with their compression features, after step 7.
- **View formats**: a texture (or the surface) may list its format's twin in
  `view_formats`, and a view may then have either format (`format` in the view
  desc, 0 for the texture's). Render passes and pipelines match on the view's
  format, as WebGPU's do.
- **The surface** is configured as WebGPU's canvas is: `format` is
  `RGBA8_UNORM`, `BGRA8_UNORM` or `RGBA16_FLOAT`, never an sRGB format, with
  `usage` and `view_formats`. `rc_gfx_surface_preferred_format()` is
  `RGBA8_UNORM` on GL, as `getPreferredCanvasFormat()` is `rgba8unorm` or
  `bgra8unorm`. In the default srgb colour space, what is drawn to it goes to
  the screen as it is, so blending happens in sRGB, and the samples look
  exactly as WebGPU's do.
- **Drawing in linear colour** is WebGPU's way: list the sRGB twin in the
  surface's `view_formats` and draw through a view of it, so shaders, clear
  colours and vertex colours are linear, blending and interpolation are right,
  and the hardware encodes as it writes. `editor.c` does, and text (step 8)
  will. (`colorSpace: "srgb-linear"` is the other way, with `RGBA16_FLOAT`.)
- **The surface's colour space, tone mapping and alpha mode**: `color_space`
  (`srgb`, `srgb-linear`, `display-p3`, `display-p3-linear`: HTML's
  `PredefinedColorSpace`), `tone_mapping.mode` (`standard`, `extended`) and
  `alpha_mode` (`opaque`, `premultiplied`), zero being WebGPU's defaults
  (`srgb`, `standard`, `opaque`). They say how the surface's values are shown,
  so they act at present (below).
  - The window shows srgb, or display-p3 where it can: a canvas, where the
    browser has `drawingBufferColorSpace` (Chrome does), which is set at
    configure for the display-p3 spaces, and for `RGBA16_FLOAT`, whose srgb
    values can lie outside srgb's gamut (HTML's example: srgb 1.035, -0.175,
    -0.140 shows on display-p3 as 0.948, 0.106, 0.01). Natively X11 has no
    colour management, so the window is taken to be srgb, as displays mostly
    are.
  - Colours outside the window's gamut are clipped (HTML leaves how they are
    brought in to the implementation; CSS maps them more gently). `extended`
    is shown as `standard`: neither X11 nor WebGL2 portably shows HDR, so
    there is no headroom to show brighter values in. (WebGPU expects an
    implementation that can't to leave `toneMapping` out of
    `getConfiguration()`; there is no `getConfiguration` yet, nor
    `unconfigure`.)
  - `opaque` shows alpha as 1. `premultiplied` composites over what is behind
    the canvas, so the WebGL context has alpha, premultiplied, and an opaque
    surface writes alpha 1. Natively the window is the page, and black: a
    transparent window (a 32-bit ARGB visual and a compositor, chosen before
    the window opens) would be an `rc_app_desc` option, if ever wanted.

On GL:

- **ES 3.0 and WebGL2 have no views of another format**, so a texture with a
  twin has a GL texture for each encoding (`rc_gl_storage`), each made the
  first time it is needed, so one never used costs nothing (the editor's
  surface has only its sRGB one). Drawing leaves the contents in one, and a
  pass that loads or samples through a view of the other copies them across
  first with a conversion draw
  (`gfx/gl/present.c`): a triangle covering the target, whose fragment shader
  fetches each texel and encodes (sRGB to plain) or decodes (plain to sRGB,
  which encodes as it writes). Every byte survives both ways: all 256 values
  in every channel, on Mesa natively, and in Chrome on the GPU (ANGLE over GL)
  and SwiftShader. An app that only ever draws through one view never copies.
  Sampling reads through the view's encoding in the same way. A mip is copied
  when it is used, all its layers with it. The draw reads a 2D texture, so the
  layers of arrays, cubes and 3D textures are each copied to one first, with
  `glCopyTexSubImage2D`, which keeps their bytes.
- **BGRA is held as RGBA**, as neither can draw to BGRA. Only
  `write_texture`, which swaps them, and later copies between textures and
  buffers, see the order of the bytes.
- **`RGBA16_FLOAT`** needs `EXT_color_buffer_float` or
  `EXT_color_buffer_half_float` to be drawn to, enabled at `rc_gfx_init` on
  wasm; WebGPU can always draw to it, so without one, making such a texture or
  surface is reported and asserts. Mesa (radeonsi) and Chrome (GPU and
  SwiftShader) have it.
- **Presenting** blits a plain 8-bit surface whose colours need no converting
  (srgb shown as srgb, or display-p3 as display-p3), then sets the window's
  alpha to 1 if opaque. Everything else is a conversion draw, which takes the
  value WebGPU's texture holds, undoes premultiplying, decodes it to linear if
  its space is encoded, converts the primaries (the CSS Color 4 matrices,
  derived again from the primaries), clamps, encodes, premultiplies again, and
  writes alpha 1 if opaque. sRGB's transfer function is extended to negative
  values by symmetry, as CSS's is, for `RGBA16_FLOAT`'s values outside the
  gamut. Checked natively against values computed apart (within one step of 8
  bits, at a tie), and in Chrome: a display-p3 canvas drawn into an srgb 2D
  canvas reads back as the native conversion does (138, 59, 198 for the
  display-p3 colour 0.5, 0.25, 0.75), premultiplied composites over the page,
  and opaque shows black where WebGPU's helloTriangle clears to transparent. A
  surface drawn through an sRGB view can't be blitted: a blit from an
  `SRGB8_ALPHA8` texture to a framebuffer that isn't sRGB decodes (measured on
  Mesa, and in Chrome on the GPU and SwiftShader), the window's can't portably
  be sRGB in a browser (Chromium has `drawingBufferStorage`, Firefox and
  Safari don't), and WebGL2 has no `EXT_texture_sRGB_decode` to turn that off.
  So it is drawn by a conversion draw that encodes, flipped; an `RGBA16_FLOAT`
  surface always is, as a blit can't go from float to 8 bits. The encoding
  draw costs about 0.15 ms more than the blit at 1920x1080 on the same Radeon:
  natively 0.7 to 1.0 ms against 0.55 to 0.9 ms (both noisier than in 6c, and
  in a later run all three, blit, blit and alpha, and draw, near 1.1 ms), and
  in Chrome 0.75 ms against 0.6 ms (a GPU timer query); on SwiftShader, 14 ms
  against 9.5 ms. A WebGPU backend configures the canvas as given, and
  Vulkan's swapchain can be sRGB itself.

### The GL backend

- **Pipelines** link the two entry points' GLSL ES programs into one GL
  program, matching stage values by their `rc_var_N` names. Each block gets a
  uniform buffer binding point (`glUniformBlockBinding`); textures are bound
  otherwise ([step 7](#textures-samplers-and-blending-text-step-7)). An `'auto'` layout comes from the bindings the entry points
  use, and bind groups made against it know their binding points, so
  `set_bind_group` is `glBindBufferRange` calls. The points come from the
  layout, not the program (group g's at a fixed base for g, then in binding
  order), so explicit layouts shared between pipelines, if they are ever
  wanted, fit without changing the scheme. The base
  is 6g for uniform buffers: ES 3.0 and WebGL2 promise 24 binding points, a
  quarter each for the 4 groups. The promised least is used, not the driver's
  limit, so a program that runs on one runs on all.
- **Commands** are recorded in an array, 24 bytes each, with the render passes'
  descriptors, far bigger, in another beside it.
- **Buffers**: `mapped_at_creation` writes to CPU memory that `unmap` uploads.
  Other new buffers are filled with zeros, as GL leaves them undefined.
  `queue_write_buffer` is `glBufferSubData` at once, which with replay at
  submit gives WebGPU's ordering. Buffers are only ever written through
  `GL_COPY_WRITE_BUFFER`. WebGL2 types a buffer by the first target it is
  bound to other than the copy targets, but a buffer first bound to a copy
  target becomes one that can never hold indices, so an `INDEX` buffer must
  be bound to `GL_ELEMENT_ARRAY_BUFFER` first (with vertex array 0 bound).
- **Vertex input**: a VAO per pipeline. ES 3.0 has no separate attribute
  formats and bindings, so the attribute pointers are set again at a draw when
  the vertex buffers changed. Step mode is `glVertexAttribDivisor`. There are
  no base-vertex or base-instance draws, so `base_vertex` and `first_instance`
  will shift the attribute offsets, and assert if the shader reads
  `vertex_index` or `instance_index` (which needs packages to record it).
- **Render passes**: a framebuffer made once per set of attachments and
  cached, until one of its textures goes (copies between twins make their own,
  as two for every layer would fill the cache). Load ops are `glClearBuffer*`,
  discarding stores `glInvalidateFramebuffer`. `depth24plus` is
  `GL_DEPTH_COMPONENT24`. Each texture knows whether its contents are
  defined: WebGPU's start as zeros, and read as zeros again once discarded,
  so loading one that is undefined clears it to zeros.
- **What ES 3.0 and WebGL2 can't do is an assert**, not emulated: `INDEX`
  sharing a buffer with another usage (WebGL2 forbids it), a vertex buffer
  stride over 255 (WebGL's limit) or of 0, drawing to a mip other than the
  first (for now), blending or write
  masks that differ between colour targets, and storage buffers (an error at
  pipeline creation). The uniform buffer offset alignment is reported as 256
  (asserted at start to be a multiple of GL's), and a uniform binding may be
  at most 16 KiB, the least ES 3.0 promises, where WebGPU's default is 64 KiB.
  It must be at least what the shader reads rounded up to 16 bytes, as GL
  pads std140 blocks to 16 and WebGL refuses to draw with less bound.
- **wasm**: `gl.js` gains a table mapping integer names to WebGL objects,
  and takes GL's own parameters, decoding pointers into the module's memory.
  `gl.h` grows to match.
- **Left from 6c's review**, to settle when they matter:
  - A render pass's handle is its encoder's, so an ended pass's handle works
    again once the encoder begins another pass. WebGPU calls it invalid.
  - The surface's size is `rc_app_size()`. Not verified either way: a browser
    may make the drawing buffer smaller than the canvas, and Mesa's drawable
    may lag a resize by a frame, either of which would put the copy in the
    wrong place. `drawingBufferWidth` and `eglQuerySurface` give the real
    size.
  - A GL 4.6 backend using `glClipControl`'s upper-left origin may find the
    driver already reverses the front face (said of Mesa, not checked), so it
    must not reverse it again as the ES path does.

### Examples

`src/richc/app/examples/`, one directory per sample (`hello_triangle`,
`rotating_cube`, `textured_cube`, and `text`, which is our own), each a native
program and a page on the GitHub Pages site, at `examples/<name>/`. Each ends
with `RC_MAIN(run)` (`app.h`), which defines `main` natively and the `start`
export on wasm.
The mesh and shader that samples share are in `meshes/` and `shaders/`.
`rc_add_example` in the examples' CMakeLists.txt builds one, and on wasm its
page from `web/index.html.in` and the shared `web/example.js`.
`RICHC_BUILD_EXAMPLES` turns them off. The others' shaders and cube data come
from the WebGPU samples, so they keep its BSD-3-Clause notice.

### Testing

- **Pixel tests** (`test/test_gfx.c`, `test/test_gfx_blend.c` for blending
  and write masks, `test/test_gfx_texture.c` for textures and samplers,
  `test/test_gfx_dimensions.c` for mips, arrays, cubes and 3D textures, and
  `test/test_gfx_text.c` for text),
  drawing on a device with no window through a private hook
  (`src/gfx/headless.h`). There, a GL error asserts in a debug build, as GL
  skips what it refuses and the pixels may not show it.
  `rc_gfx_init_headless` makes the device, natively on EGL's surfaceless platform (whichever vendor's EGL
  has it: Mesa's, NVIDIA's) and on wasm on the page's WebGL2 context; present
  draws to a texture standing in for the window; `rc_gfx_read_surface` and
  `rc_gfx_read_window` read back the surface's texture, as WebGPU lays it out,
  and what present showed. Where there is no GL (node, or no EGL) the tests
  skip at run time (`rc_test_skip`, added to core for them). Renderers differ
  at edges, so they check points well inside and outside each shape rather
  than hash images, and colours whose results lie clear of rounding ties.
  They cover orientation and winding (culling both ways round), depth (the
  nearer of two overlapping shapes whichever is drawn first, and depth
  outside WebGPU's 0 to 1 clipped), instancing, bind groups (an empty group 0
  and uniform offsets), load and store ops, sRGB views and the copy between a
  texture's GL textures, BGRA's byte order, and present: the flip, alpha
  modes, colour spaces and a float surface.
- **Run on** NVIDIA's and Mesa's EGL (radeonsi and llvmpipe) natively, and
  SwiftShader in Chrome (`run_wasm_tests_chrome.mjs` gives its page a WebGL2
  canvas). They found an NVIDIA quirk, worked round in `present.c`:
  invalidating a framebuffer bound for reading drops work still to be done in
  the one bound for drawing (the clear that makes the window opaque, and the
  conversion draw that shows the surface), so present invalidates through the
  drawing binding. CI checks that the gfx tests drew rather than skipped.
- What has no pixel to show (recording, layouts, binding points) is covered by
  the draws that depend on it, not by tests of the backend's private
  functions.
- The examples, run by hand natively and in the browser.

### Steps

Each followed by an adversarial review.

- **6a. The headers and the samples.** `app.h` and `gfx.h` for step 6, and both
  samples written against them, reviewed together before anything is built
  behind them.
- **6b. The frame loop, globals and depth.** `update` and its sleeps (timed
  sleeps since dropped for timers, later),
  `render` and its fraction, fixed steps, `rc_app_size` and `rc_app_quit`,
  natively and on wasm; gfx's device, queue and surface made global;
  `editor.c` sleeping until an event. In core, `rc_inf_f32()` and the
  projections.
- **6c. `helloTriangle`.** Shader modules, pipelines, `set_pipeline` and
  `draw`, the flip and the copy at present, the GL and `gl.js` additions, and
  the examples' build. Natively, then wasm. Measure the copy.
- **6d. `rotatingCube`.** Pipelines' `'auto'` layouts and their binding points,
  buffers, `mapped_at_creation`, `queue_write_buffer`, bind groups and
  `bind_group_layout`, vertex buffers and attributes, depth, and a depth
  texture. (The layouts moved here from 6c, which binds nothing, so they are
  tested by the first sample that uses them. A `first_instance` other than 0
  stays asserted until something needs it: supporting it needs to know
  whether a shader reads `instance_index`, which packages don't record.)
- **6e. The tests above** (done).

### Textures, samplers and blending (text step 7)

`gfx.h` gains `rc_gfx_sampler`, `rc_gfx_queue_write_texture`, blending and
write masks for colour targets with `rc_gfx_render_pass_set_blend_constant`,
and textures of every WebGPU dimension and every format that has no stencil
and needs no optional feature. (1D is there for the backends to come: GL ES
can't read a 1D texture, and nothing can draw to one, so it asserts.) `textured_cube` is WebGPU's `texturedCube` in C,
with an image it makes itself until PNG loading exists.

- **WebGPU's compatibility mode is the measure of what GL ES can't do.** It
  exists for ES 3.1 class hardware, so what it forbids, gfx asserts, on every
  backend, and nothing else if we can help it. `gfx.h` lists them:
  - a texture is bound as one view dimension, chosen when it is made
    (`texture_binding_view_dimension`), and never as a cube array;
  - a bind group's view shows every array layer, though it may leave out mips;
  - one draw's views of the same texture show the same mips;
  - colour targets share one blend state and write mask;
  - a stage uses at most 16 pairs of texture and sampler;
  - a 2D texture is at most 4096 texels each way with 256 layers, and a 3D one
    2048, all of which GL is checked for at the start.

  Where compatibility mode is stricter than we need, we keep WebGPU's core
  behaviour: views may have the sRGB twin's format, and `textureLoad` may read
  depth. What WGSL has and ES 3.0 lacks, the translator refuses already: 1D,
  multisampled and cube array textures.
- **`'auto'` layouts decide what may be sampled.** Every plain sampler in one is
  a filtering sampler, so a texture used with it must have a filterable
  format, even if its filters are nearest. GL would let 32-bit floats and
  depth through, and WebGPU wouldn't, so making the bind group asserts.
- **Colours are four floats**, where WebGPU's are doubles. The one loss is
  clearing a 32-bit integer target to more than 2^24, which isn't worth
  doubles everywhere else.
- **A binding is one resource**: `.resource = {.sampler = s}`,
  `{.texture_view = v}` or `{.buffer = b}`, exactly one set (asserted). WebGPU
  now takes a bare texture there too; ours is always a view.
- **`write_texture` takes its two layout structs by value**, being small and
  never kept. Rows run from the top, so an `rc_image` uploads with
  `.bytes_per_row = image.stride`, sub-images included.
- **A write mask of nothing** needs a value of its own
  (`RC_GFX_COLOR_WRITE_NOTHING`), as zero means `ALL`.

On GL:

- **Texture units belong to the pipeline**, not to the bind group layout as
  uniform buffers' binding points do. GLSL combines a texture with a sampler
  in one unit, and which pairs there are is the shader's business, so each
  combined sampler of the program gets a unit when it is linked, and a draw
  binds each unit's texture and sampler from the groups set. ES 3.0 promises
  16 units a stage and 32 in all. Explicit layouts, when they come, fit this
  too, as nothing in a bind group names a unit.
- **Samplers** are GL sampler objects. A texture read without one
  (`textureLoad`) has `GL_NEAREST_MIPMAP_NEAREST` set on itself, so that every
  mip can be fetched, and sampler 0 bound, so that it counts.
  Anisotropy needs `EXT_texture_filter_anisotropic`; without it, it is 1, as
  WebGPU allows.
- **A view's mips** are the texture's `GL_TEXTURE_BASE_LEVEL` and `MAX_LEVEL`,
  set each time it is bound. They are the texture's, not the unit's, hence
  compatibility mode's rule that a draw's views of a texture show the same
  mips, which a draw asserts.
- **A view's format** picks the GL texture of its encoding, as render passes
  do, so sampling through the twin copies the contents of the view's mips
  across first if they are in the other.
- **What a GL texture is** (2D, array, cube or 3D) is fixed when it is made, so
  it comes from the texture's `texture_binding_view_dimension`. Each layer,
  face or slice is attached, and written, one at a time.
- **`write_texture`** is `glTexSubImage`, always of rows with no gaps between
  them (`GL_UNPACK_ALIGNMENT` 1). If the caller's have gaps, or are BGRA, whose
  bytes must be swapped, they are packed in scratch first, about 64 KB at a
  time. That is simpler than `GL_UNPACK_ROW_LENGTH`, which only takes strides
  of whole texels, and copies just what is written. `gl.js` copies data that
  isn't aligned for the typed array WebGL wants.
- **Zeros**: a texture is cleared to zeros before the first use that could show
  what is undefined: sampling it, loading it, or drawing or writing to only
  part of it. What is defined is tracked for each mip, its layers or slices
  together, which needs only a byte a mip. So the first write or draw to one
  layer writes zeros to the whole mip, once, and discarding one layer of
  several clears it instead. A render pass clears; anything else writes zeros,
  which works for every format, those that can't be drawn to included.
- **Reading through both encodings** in one pass is allowed, so a texture knows
  which of its two GL textures hold its contents, one or both. Copying them
  across takes a draw, so textures a pass binds are made ready before it
  begins.
- **A table of formats** gives each one's GL formats, size, how it is sampled,
  and whether it can be drawn to, blended, filtered and written. Drawing to
  any float format needs `EXT_color_buffer_float`, or for 16-bit ones,
  `EXT_color_buffer_half_float`.
  Integer targets are cleared with `glClearBufferiv` and `uiv`, the clear
  value clamped to the format's range before it is converted, as a float can
  round up past it.
- **Blending and the write mask** are set with the pipeline, once for all its
  targets. A clear ignores the mask, as WebGPU's do, and conversion draws turn
  both off. Each pass starts with a blend constant of zeros, and WebGL2 may
  clamp one to 0 to 1 even for float targets, which WebGPU wouldn't. A target
  whose mask is nothing needs no output from the shader.
- **Drawing to what a pass reads** is an error in WebGPU, which looks at each
  mip and layer, through every bind group set in the pass. So a pass asserts
  only if a view bound takes in the mip it draws to: reading one mip while
  drawing the next, as making mips does, is allowed, and by ES 3.0 too, where
  `GL_TEXTURE_MAX_LEVEL` leaves the attached mip out. Browsers' WebGL2 allows
  it as well: measured for every kind of texture, in Chrome (on the GPU and
  SwiftShader) and Firefox, which refuse a range that takes in the mip drawn.

Steps, each followed by an adversarial review:

- **7a. The header and the sample** (done), reviewed together before anything is
  built behind them.
- **7b. `texturedCube`** (done). The table of formats, 2D textures,
  `write_texture`, samplers, and binding textures, the surface's too. Natively,
  then wasm, with pixel tests of orientation, filtering, address modes,
  strides, sRGB and each format. The asserts are untested, as `test.h` has no
  way to expect one.
- **7c. Blending and write masks** (done), with pixel tests of every factor and
  operation, and of blending in linear through an sRGB view.
- **7d. Mips, arrays, cubes and 3D textures** (done): written, drawn to and
  sampled, and the copies between twins for all of them, with samplers' LOD
  clamps and mipmap filters, which show nothing until there are mips.

Not yet: stencil, multisampling and its resolves, compressed formats, copies
between textures and buffers, and storage textures.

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
- On GL 4.6, set `glClipControl` for 0 to 1 depth and an upper-left origin.
  The GLSL ES 3.00 vertex shaders remap depth and flip y themselves (see
  [Y down](#y-down-on-gl)).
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

1. **A render thread.** Step 6 fixes the rule that makes one possible (gfx is
   used only in init, resize, render and deinit); still open is how update
   hands its state to render, and whether richc helps with that.
2. **High-DPI.** Whether window sizes are in pixels or in points, and how the
   render callback learns the scale.
