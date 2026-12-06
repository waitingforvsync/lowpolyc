// test_loop.c
//
// Tests for the frame loop, which every platform shares (src/loop.c): its timing, input passed to
// its callbacks, and the resize stage.

#include "loop.h"

#include "richc/test.h"

// Nanoseconds in a millisecond, as a uint64_t so times of more than two seconds fit
#define MS 1000000ull

// The window's size, for the frames whose size does not matter
static const rc_vec2i window = {.x = 640, .y = 480};

// What the callbacks saw, and what update returns next.
typedef struct recorder {
    rc_app_loop *loop;

    uint32_t events;
    uint32_t updates;
    uint32_t renders;
    uint32_t resizes;
    rc_vec2i resized;     // the last resize's size
    rc_vec2i rendered;    // the last render's size

    // What ran, in order: r for resize, u for update, d for render
    char order[16];
    uint32_t order_len;
    uint64_t elapsed;     // the last update's, and their total
    uint64_t total_elapsed;
    float fraction;       // the last render's

    uint8_t next;                // rc_app_next, what update returns
    const uint8_t *answers;      // rc_app_next, what the first answer_count updates return instead
    uint32_t answer_count;
    uint32_t quit_after;         // quit in this update (counting from 1), or 0
    bool quit_in_event;          // quit in every event
    bool quit_in_render;         // quit in every render
    bool quit_in_resize;         // quit in every resize
} recorder;


// Note that what c stands for ran.
static void record_order(recorder *r, char c)
{
    if (r->order_len < sizeof(r->order) - 1) {
        r->order[r->order_len++] = c;
    }
}


// A key down, standing for any event in the timing tests.
static void record_event(void *user, rc_scancode scancode, rc_key key, uint8_t modifiers)
{
    recorder *r = user;

    (void)scancode;
    (void)key;
    (void)modifiers;
    r->events++;
    if (r->quit_in_event) {
        rc_app_loop_quit(r->loop, 4);
    }
}


static void record_resize(void *user, rc_vec2i size)
{
    recorder *r = user;

    r->resizes++;
    r->resized = size;
    record_order(r, 'r');
    if (r->quit_in_resize) {
        rc_app_loop_quit(r->loop, 6);
    }
}


static rc_app_next record_update(void *user, uint64_t elapsed)
{
    recorder *r = user;

    r->updates++;
    record_order(r, 'u');
    r->elapsed = elapsed;
    r->total_elapsed += elapsed;
    if (r->updates == r->quit_after) {
        rc_app_loop_quit(r->loop, 3);
    }

    uint32_t answer = r->updates - 1;

    return (rc_app_next)(answer < r->answer_count ? r->answers[answer] : r->next);
}


static void record_render(void *user, rc_vec2i size, float fraction)
{
    recorder *r = user;

    r->renders++;
    record_order(r, 'd');
    r->rendered = size;
    r->fraction = fraction;
    if (r->quit_in_render) {
        rc_app_loop_quit(r->loop, 5);
    }
}


// A loop for r, with updates every interval (0: lockstep).
static rc_app_loop recording_loop(recorder *r, uint64_t interval)
{
    return rc_app_loop_make(&(rc_app_desc) {
        .user = r,
        .update_interval = interval,
        .resize = record_resize,
        .update = record_update,
        .render = record_render,
        .key_down = record_event
    });
}


RC_TEST(loop, first_frame_is_due_at_once)
{
    recorder r = {.next = RC_APP_NEXT_EVENT};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    RC_CHECK_TRUE(rc_app_loop_is_frame_due(&loop));

    // One update before the first render, with nothing elapsed
    rc_app_loop_frame(&loop, 5 * MS, window);
    RC_CHECK(r.updates, ==, 1u);
    RC_CHECK(r.elapsed, ==, 0ull);
    RC_CHECK(r.renders, ==, 1u);
    RC_CHECK(r.fraction, ==, 1.0f);
}


RC_TEST(loop, lockstep_updates_by_the_time_between_frames)
{
    recorder r = {.next = RC_APP_NEXT_REFRESH};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 100 * MS, window);

    // Asking for the next refresh, the next frame is due then
    RC_CHECK_TRUE(rc_app_loop_is_frame_due(&loop));
    rc_app_loop_frame(&loop, 116 * MS, window);
    rc_app_loop_frame(&loop, 133 * MS, window);
    RC_CHECK(r.updates, ==, 3u);
    RC_CHECK(r.renders, ==, 3u);
    RC_CHECK(r.elapsed, ==, 17u * MS);
    RC_CHECK(r.total_elapsed, ==, 33u * MS);
    RC_CHECK(r.fraction, ==, 1.0f);
}


RC_TEST(loop, sleeps_until_an_event)
{
    recorder r = {.next = RC_APP_NEXT_EVENT};
    rc_app_loop loop = recording_loop(&r, 0);
    rc_app_event key = {.type = RC_APP_EVENT_TYPE_KEY_DOWN};

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    RC_CHECK_FALSE(rc_app_loop_is_frame_due(&loop));

    // An event goes to the app, and a frame is due at once
    rc_app_loop_event(&loop, &key);
    RC_CHECK(r.events, ==, 1u);
    RC_CHECK_TRUE(rc_app_loop_is_frame_due(&loop));

    // Several events before the frame share it, and the time asleep is never updated
    rc_app_loop_event(&loop, &key);
    rc_app_loop_frame(&loop, 20 * MS, window);
    RC_CHECK(r.events, ==, 2u);
    RC_CHECK(r.updates, ==, 2u);
    RC_CHECK(r.renders, ==, 2u);
    RC_CHECK(r.elapsed, ==, 0ull);
    RC_CHECK(r.fraction, ==, 1.0f);
    RC_CHECK_FALSE(rc_app_loop_is_frame_due(&loop));
}


RC_TEST(loop, redraw_brings_a_frame)
{
    recorder r = {.next = RC_APP_NEXT_EVENT};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    rc_app_loop_redraw(&loop);
    RC_CHECK_TRUE(rc_app_loop_is_frame_due(&loop));
    rc_app_loop_frame(&loop, 5 * MS, window);
    RC_CHECK(r.renders, ==, 2u);
    RC_CHECK(r.events, ==, 0u);
    RC_CHECK_FALSE(rc_app_loop_is_frame_due(&loop));
}


RC_TEST(loop, lockstep_elapsed_is_capped_after_a_stall)
{
    recorder r = {.next = RC_APP_NEXT_REFRESH};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    rc_app_loop_frame(&loop, 10000 * MS, window);
    RC_CHECK(r.elapsed, ==, RC_APP_MAX_CATCH_UP);
}


RC_TEST(loop, lockstep_runs_on_from_the_frame_that_woke_it)
{
    recorder r = {.next = RC_APP_NEXT_EVENT};
    rc_app_loop loop = recording_loop(&r, 0);
    rc_app_event key = {.type = RC_APP_EVENT_TYPE_KEY_DOWN};

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);

    // The event wakes an animation, which runs from the frame it woke at
    rc_app_loop_event(&loop, &key);
    r.next = RC_APP_NEXT_REFRESH;
    rc_app_loop_frame(&loop, 60000 * MS, window);
    RC_CHECK(r.elapsed, ==, 0ull);
    RC_CHECK_TRUE(rc_app_loop_is_frame_due(&loop));
    rc_app_loop_frame(&loop, 60016 * MS, window);
    RC_CHECK(r.elapsed, ==, 16u * MS);
}


RC_TEST(loop, fixed_steps_catch_up_and_give_the_fraction)
{
    recorder r = {.next = RC_APP_NEXT_REFRESH};
    rc_app_loop loop = recording_loop(&r, 10 * MS);

    r.loop = &loop;

    // The first frame takes one step, and draws from its start
    rc_app_loop_frame(&loop, 0, window);
    RC_CHECK(r.updates, ==, 1u);
    RC_CHECK(r.elapsed, ==, 10u * MS);
    RC_CHECK(r.fraction, ==, 0.0f);

    // 25 ms later, two more steps are due, with half a step left over
    rc_app_loop_frame(&loop, 25 * MS, window);
    RC_CHECK(r.updates, ==, 3u);
    RC_CHECK(r.fraction, ==, 0.5f);

    // 4 ms more is still within the step, so no update, but render still runs
    rc_app_loop_frame(&loop, 29 * MS, window);
    RC_CHECK(r.updates, ==, 3u);
    RC_CHECK(r.renders, ==, 3u);
    RC_CHECK(r.fraction, ~=, 0.9f);

    // 1 ms more completes it
    rc_app_loop_frame(&loop, 30 * MS, window);
    RC_CHECK(r.updates, ==, 4u);
    RC_CHECK(r.fraction, ==, 0.0f);
    RC_CHECK(r.total_elapsed, ==, 40u * MS);
}


RC_TEST(loop, fixed_steps_drop_a_stall)
{
    recorder r = {.next = RC_APP_NEXT_REFRESH};
    rc_app_loop loop = recording_loop(&r, 10 * MS);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    rc_app_loop_frame(&loop, 5000 * MS, window);

    // The first step, then a quarter of a second's worth
    RC_CHECK(r.updates, ==, 1u + 25u);
}


RC_TEST(loop, no_update_renders_every_refresh)
{
    recorder r = {0};
    rc_app_loop loop = rc_app_loop_make(&(rc_app_desc) {.user = &r, .render = record_render});

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    RC_CHECK_TRUE(rc_app_loop_is_frame_due(&loop));
    rc_app_loop_frame(&loop, 16 * MS, window);
    RC_CHECK(r.renders, ==, 2u);
    RC_CHECK(r.fraction, ==, 1.0f);
}


RC_TEST(loop, no_callbacks_at_all)
{
    rc_app_loop loop = rc_app_loop_make(&(rc_app_desc) {0});
    rc_app_event key = {.type = RC_APP_EVENT_TYPE_KEY_DOWN};

    rc_app_loop_init(&loop);
    rc_app_loop_event(&loop, &key);
    rc_app_loop_frame(&loop, 0, window);
    rc_app_loop_deinit(&loop);
    RC_CHECK_TRUE(rc_app_loop_is_frame_due(&loop));
}


RC_TEST(loop, quitting_in_update_skips_render)
{
    recorder r = {.next = RC_APP_NEXT_REFRESH, .quit_after = 2};
    rc_app_loop loop = recording_loop(&r, 0);
    rc_app_event key = {.type = RC_APP_EVENT_TYPE_KEY_DOWN};

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    rc_app_loop_frame(&loop, 16 * MS, window);
    RC_CHECK(r.updates, ==, 2u);
    RC_CHECK(r.renders, ==, 1u);
    RC_CHECK_TRUE(loop.quit);
    RC_CHECK(loop.status, ==, 3);

    // Then nothing more: no frames due, no events, no updates
    RC_CHECK_FALSE(rc_app_loop_is_frame_due(&loop));
    rc_app_loop_event(&loop, &key);
    rc_app_loop_frame(&loop, 32 * MS, window);
    RC_CHECK(r.events, ==, 0u);
    RC_CHECK(r.updates, ==, 2u);
    RC_CHECK(r.renders, ==, 1u);
}


RC_TEST(loop, quitting_stops_fixed_steps)
{
    recorder r = {.next = RC_APP_NEXT_REFRESH, .quit_after = 3};
    rc_app_loop loop = recording_loop(&r, 10 * MS);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    rc_app_loop_frame(&loop, 100 * MS, window);
    RC_CHECK(r.updates, ==, 3u);
    RC_CHECK(r.renders, ==, 1u);
}


RC_TEST(loop, quitting_before_the_first_frame)
{
    recorder r = {0};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_quit(&loop, 1);
    RC_CHECK_FALSE(rc_app_loop_is_frame_due(&loop));
    rc_app_loop_frame(&loop, 0, window);
    RC_CHECK(r.updates, ==, 0u);
    RC_CHECK(r.renders, ==, 0u);

    // The first status stands
    rc_app_loop_quit(&loop, 2);
    RC_CHECK(loop.status, ==, 1);
}


RC_TEST(loop, fixed_steps_sleep_until_an_event)
{
    recorder r = {.next = RC_APP_NEXT_EVENT};
    rc_app_loop loop = recording_loop(&r, 10 * MS);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    RC_CHECK_FALSE(rc_app_loop_is_frame_due(&loop));

    // Shown again a minute later, the steps start over, as at the first frame: one step, drawn
    // from its start
    rc_app_loop_redraw(&loop);
    RC_CHECK_TRUE(rc_app_loop_is_frame_due(&loop));
    rc_app_loop_frame(&loop, 60000 * MS, window);
    RC_CHECK(r.updates, ==, 2u);
    RC_CHECK(r.elapsed, ==, 10u * MS);
    RC_CHECK(r.renders, ==, 2u);
    RC_CHECK(r.fraction, ==, 0.0f);
    RC_CHECK_FALSE(rc_app_loop_is_frame_due(&loop));
}


RC_TEST(loop, fixed_steps_run_on_from_the_frame_that_woke_them)
{
    recorder r = {.next = RC_APP_NEXT_REFRESH};
    rc_app_loop loop = recording_loop(&r, 10 * MS);
    rc_app_event key = {.type = RC_APP_EVENT_TYPE_KEY_DOWN};

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);

    // Paused part of the way into a step: the last step's answer stands
    rc_app_loop_frame(&loop, 25 * MS, window);
    r.next = RC_APP_NEXT_EVENT;
    rc_app_loop_frame(&loop, 36 * MS, window);
    RC_CHECK(r.updates, ==, 4u);
    RC_CHECK_FALSE(rc_app_loop_is_frame_due(&loop));

    // Unpaused by an event a second later, the waking frame's one step says so, and the steps run
    // on from that frame, with nothing left over from before the sleep
    rc_app_loop_event(&loop, &key);
    r.next = RC_APP_NEXT_REFRESH;
    rc_app_loop_frame(&loop, 1000 * MS, window);
    RC_CHECK(r.updates, ==, 5u);
    RC_CHECK_TRUE(rc_app_loop_is_frame_due(&loop));
    rc_app_loop_frame(&loop, 1016 * MS, window);
    RC_CHECK(r.updates, ==, 6u);
    RC_CHECK(r.fraction, ~=, 0.6f);
}


RC_TEST(loop, input_while_running_is_not_a_wake)
{
    recorder r = {.next = RC_APP_NEXT_REFRESH};
    rc_app_loop lockstep = recording_loop(&r, 0);
    rc_app_event key = {.type = RC_APP_EVENT_TYPE_KEY_DOWN};

    // In lockstep, the update covers the time since the last frame
    r.loop = &lockstep;
    rc_app_loop_frame(&lockstep, 0, window);
    rc_app_loop_event(&lockstep, &key);
    rc_app_loop_frame(&lockstep, 16 * MS, window);
    RC_CHECK(r.elapsed, ==, 16u * MS);

    // At fixed steps, the steps run on with what was left over
    recorder s = {.next = RC_APP_NEXT_REFRESH};
    rc_app_loop fixed = recording_loop(&s, 10 * MS);

    s.loop = &fixed;
    rc_app_loop_frame(&fixed, 0, window);
    rc_app_loop_frame(&fixed, 25 * MS, window);
    rc_app_loop_event(&fixed, &key);
    rc_app_loop_frame(&fixed, 31 * MS, window);
    RC_CHECK(s.updates, ==, 4u);
    RC_CHECK(s.fraction, ~=, 0.1f);
}


RC_TEST(loop, the_last_steps_answer_stands)
{
    static const uint8_t sleeping_last[] = {RC_APP_NEXT_REFRESH, RC_APP_NEXT_REFRESH, RC_APP_NEXT_REFRESH, RC_APP_NEXT_EVENT};
    static const uint8_t running_last[] = {RC_APP_NEXT_REFRESH, RC_APP_NEXT_EVENT, RC_APP_NEXT_EVENT, RC_APP_NEXT_REFRESH};
    recorder r = {.answers = sleeping_last, .answer_count = 4};
    recorder s = {.answers = running_last, .answer_count = 4};
    rc_app_loop sleeping = recording_loop(&r, 10 * MS);
    rc_app_loop running = recording_loop(&s, 10 * MS);

    // The first frame's step, then three steps in one frame
    r.loop = &sleeping;
    rc_app_loop_frame(&sleeping, 0, window);
    rc_app_loop_frame(&sleeping, 30 * MS, window);
    RC_CHECK(r.updates, ==, 4u);
    RC_CHECK_FALSE(rc_app_loop_is_frame_due(&sleeping));

    s.loop = &running;
    rc_app_loop_frame(&running, 0, window);
    rc_app_loop_frame(&running, 30 * MS, window);
    RC_CHECK(s.updates, ==, 4u);
    RC_CHECK_TRUE(rc_app_loop_is_frame_due(&running));
}


RC_TEST(loop, fraction_stays_within_0_and_1)
{
    recorder r = {.next = RC_APP_NEXT_REFRESH};
    uint64_t interval = 33333333;
    rc_app_loop loop = recording_loop(&r, interval);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);

    // A nanosecond short of a step rounds to 1 as a float, but never past it
    rc_app_loop_frame(&loop, interval - 1, window);
    RC_CHECK(r.updates, ==, 1u);
    RC_CHECK(r.fraction, <=, 1.0f);
    RC_CHECK(r.fraction, >, 0.99f);
}


RC_TEST(loop, quitting_in_event_stops_everything)
{
    recorder r = {.next = RC_APP_NEXT_REFRESH, .quit_in_event = true};
    rc_app_loop loop = recording_loop(&r, 0);
    rc_app_event key = {.type = RC_APP_EVENT_TYPE_KEY_DOWN};

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    rc_app_loop_event(&loop, &key);
    rc_app_loop_event(&loop, &key);
    RC_CHECK(r.events, ==, 1u);
    RC_CHECK(loop.status, ==, 4);
    RC_CHECK_FALSE(rc_app_loop_is_frame_due(&loop));
    rc_app_loop_frame(&loop, 16 * MS, window);
    RC_CHECK(r.updates, ==, 1u);
    RC_CHECK(r.renders, ==, 1u);
}


RC_TEST(loop, quitting_in_render_stops_the_next_frame)
{
    recorder r = {.next = RC_APP_NEXT_REFRESH, .quit_in_render = true};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    RC_CHECK(r.renders, ==, 1u);
    RC_CHECK(loop.status, ==, 5);
    RC_CHECK_FALSE(rc_app_loop_is_frame_due(&loop));
    rc_app_loop_frame(&loop, 16 * MS, window);
    RC_CHECK(r.updates, ==, 1u);
    RC_CHECK(r.renders, ==, 1u);
}


// ---- the resize stage ----

RC_TEST(loop, resize_runs_before_the_first_update_and_render)
{
    recorder r = {.next = RC_APP_NEXT_EVENT};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    RC_CHECK(r.resizes, ==, 1u);
    RC_CHECK_TRUE(rc_vec2i_is_equal(r.resized, window));
    RC_CHECK_TRUE(rc_vec2i_is_equal(r.rendered, window));
    RC_CHECK(rc_str_from_cstr(r.order), ==, RC_STR("rud"));
}


RC_TEST(loop, resize_runs_only_when_the_size_changes)
{
    recorder r = {.next = RC_APP_NEXT_REFRESH};
    rc_app_loop loop = recording_loop(&r, 0);
    rc_vec2i larger = rc_vec2i_make(800, 600);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    rc_app_loop_frame(&loop, 16 * MS, window);
    RC_CHECK(r.resizes, ==, 1u);

    // However many sizes the window went through since the last frame, the next frame gives
    // resize the one it is now, once, before that frame's update and render
    rc_app_loop_frame(&loop, 33 * MS, larger);
    RC_CHECK(r.resizes, ==, 2u);
    RC_CHECK_TRUE(rc_vec2i_is_equal(r.resized, larger));
    RC_CHECK_TRUE(rc_vec2i_is_equal(r.rendered, larger));
    RC_CHECK(rc_str_from_cstr(r.order), ==, RC_STR("rudud" "rud"));
    rc_app_loop_frame(&loop, 50 * MS, larger);
    RC_CHECK(r.resizes, ==, 2u);
}


RC_TEST(loop, quitting_in_resize_skips_update_and_render)
{
    recorder r = {.next = RC_APP_NEXT_REFRESH, .quit_in_resize = true};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    RC_CHECK(r.resizes, ==, 1u);
    RC_CHECK(r.updates, ==, 0u);
    RC_CHECK(r.renders, ==, 0u);
    RC_CHECK(loop.status, ==, 6);
}


RC_TEST(loop, quitting_in_resize_on_waking_skips_update_and_render)
{
    recorder r = {.next = RC_APP_NEXT_EVENT};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    r.quit_in_resize = true;
    rc_app_loop_redraw(&loop);
    rc_app_loop_frame(&loop, 100 * MS, rc_vec2i_make(800, 600));
    RC_CHECK(r.resizes, ==, 2u);
    RC_CHECK(r.updates, ==, 1u);
    RC_CHECK(r.renders, ==, 1u);
    RC_CHECK(loop.status, ==, 6);
}


RC_TEST(loop, quitting_in_the_waking_update_skips_render)
{
    recorder r = {.next = RC_APP_NEXT_EVENT, .quit_after = 2};
    rc_app_loop loop = recording_loop(&r, 10 * MS);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    rc_app_loop_redraw(&loop);
    rc_app_loop_frame(&loop, 100 * MS, window);
    RC_CHECK(r.updates, ==, 2u);
    RC_CHECK(r.renders, ==, 1u);
    RC_CHECK(loop.status, ==, 3);
    RC_CHECK_FALSE(rc_app_loop_is_frame_due(&loop));
}


// ---- input ----

// What each input callback saw: how many times each was called, and the last arguments.
typedef struct input_record {
    uint32_t calls[RC_APP_EVENT_TYPE_HIDDEN + 1];
    uint32_t key;        // rc_key
    uint32_t codepoint;
    rc_vec2i position;
    rc_vec2f wheel;
    uint16_t scancode;   // rc_scancode
    uint8_t button;      // rc_mouse_button
    uint8_t modifiers;
} input_record;


static void input_key(input_record *in, rc_app_event_type type, rc_scancode scancode, rc_key key, uint8_t modifiers)
{
    in->calls[type]++;
    in->scancode = (uint16_t)scancode;
    in->key = key;
    in->modifiers = modifiers;
}


static void input_key_down(void *user, rc_scancode scancode, rc_key key, uint8_t modifiers)
{
    input_key(user, RC_APP_EVENT_TYPE_KEY_DOWN, scancode, key, modifiers);
}


static void input_key_up(void *user, rc_scancode scancode, rc_key key, uint8_t modifiers)
{
    input_key(user, RC_APP_EVENT_TYPE_KEY_UP, scancode, key, modifiers);
}


static void input_key_repeat(void *user, rc_scancode scancode, rc_key key, uint8_t modifiers)
{
    input_key(user, RC_APP_EVENT_TYPE_KEY_REPEAT, scancode, key, modifiers);
}


static void input_char(void *user, uint32_t codepoint, uint8_t modifiers)
{
    input_record *in = user;

    in->calls[RC_APP_EVENT_TYPE_CHAR]++;
    in->codepoint = codepoint;
    in->modifiers = modifiers;
}


static void input_button(input_record *in, rc_app_event_type type, rc_mouse_button button, rc_vec2i position, uint8_t modifiers)
{
    in->calls[type]++;
    in->button = (uint8_t)button;
    in->position = position;
    in->modifiers = modifiers;
}


static void input_mouse_down(void *user, rc_mouse_button button, rc_vec2i position, uint8_t modifiers)
{
    input_button(user, RC_APP_EVENT_TYPE_MOUSE_DOWN, button, position, modifiers);
}


static void input_mouse_up(void *user, rc_mouse_button button, rc_vec2i position, uint8_t modifiers)
{
    input_button(user, RC_APP_EVENT_TYPE_MOUSE_UP, button, position, modifiers);
}


static void input_mouse_move(void *user, rc_vec2i position, uint8_t modifiers)
{
    input_button(user, RC_APP_EVENT_TYPE_MOUSE_MOVE, RC_MOUSE_BUTTON_NONE, position, modifiers);
}


static void input_mouse_wheel(void *user, rc_vec2f delta, uint8_t modifiers)
{
    input_record *in = user;

    in->calls[RC_APP_EVENT_TYPE_MOUSE_WHEEL]++;
    in->wheel = delta;
    in->modifiers = modifiers;
}


static void input_mouse_enter(void *user)
{
    ((input_record *)user)->calls[RC_APP_EVENT_TYPE_MOUSE_ENTER]++;
}


static void input_mouse_leave(void *user)
{
    ((input_record *)user)->calls[RC_APP_EVENT_TYPE_MOUSE_LEAVE]++;
}


static void input_focus_gained(void *user)
{
    ((input_record *)user)->calls[RC_APP_EVENT_TYPE_FOCUS_GAINED]++;
}


static void input_focus_lost(void *user)
{
    ((input_record *)user)->calls[RC_APP_EVENT_TYPE_FOCUS_LOST]++;
}


static void input_shown(void *user)
{
    ((input_record *)user)->calls[RC_APP_EVENT_TYPE_SHOWN]++;
}


static void input_hidden(void *user)
{
    ((input_record *)user)->calls[RC_APP_EVENT_TYPE_HIDDEN]++;
}


// A loop passing every kind of input to in.
static rc_app_loop input_loop(input_record *in)
{
    return rc_app_loop_make(&(rc_app_desc) {
        .user = in,
        .key_down = input_key_down,
        .key_up = input_key_up,
        .key_repeat = input_key_repeat,
        .char_typed = input_char,
        .mouse_down = input_mouse_down,
        .mouse_up = input_mouse_up,
        .mouse_move = input_mouse_move,
        .mouse_wheel = input_mouse_wheel,
        .mouse_enter = input_mouse_enter,
        .mouse_leave = input_mouse_leave,
        .focus_gained = input_focus_gained,
        .focus_lost = input_focus_lost,
        .shown = input_shown,
        .hidden = input_hidden
    });
}


// Send loop an event of type, and check it went to its own callback only.
static bool goes_to_its_callback(rc_app_loop *loop, input_record *in, rc_app_event event)
{
    input_record before = *in;

    rc_app_loop_event(loop, &event);
    for (uint32_t t = RC_APP_EVENT_TYPE_KEY_DOWN; t <= RC_APP_EVENT_TYPE_HIDDEN; t++) {
        if (in->calls[t] != before.calls[t] + (t == event.type)) {
            return false;
        }
    }

    return true;
}


RC_TEST(loop, each_input_goes_to_its_callback)
{
    input_record in = {0};
    rc_app_loop loop = input_loop(&in);

    for (uint32_t t = RC_APP_EVENT_TYPE_KEY_DOWN; t <= RC_APP_EVENT_TYPE_HIDDEN; t++) {
        RC_CHECK_TRUE(goes_to_its_callback(&loop, &in, (rc_app_event) {.type = (uint8_t)t}));
    }
}


RC_TEST(loop, input_callbacks_get_what_the_event_carries)
{
    input_record in = {0};
    rc_app_loop loop = input_loop(&in);

    rc_app_loop_event(&loop, &(rc_app_event) {
        .type = RC_APP_EVENT_TYPE_KEY_REPEAT,
        .scancode = RC_SCANCODE_Z,
        .key = 'z',
        .modifiers = RC_MODIFIER_CTRL
    });
    RC_CHECK(in.scancode, ==, RC_SCANCODE_Z);
    RC_CHECK(in.key, ==, (uint32_t)'z');
    RC_CHECK(in.modifiers, ==, RC_MODIFIER_CTRL);

    rc_app_loop_event(&loop, &(rc_app_event) {.type = RC_APP_EVENT_TYPE_CHAR, .codepoint = 0x00e9, .modifiers = RC_MODIFIER_SHIFT});
    RC_CHECK(in.codepoint, ==, 0x00e9u);
    RC_CHECK(in.modifiers, ==, RC_MODIFIER_SHIFT);

    rc_app_loop_event(&loop, &(rc_app_event) {
        .type = RC_APP_EVENT_TYPE_MOUSE_UP,
        .button = RC_MOUSE_BUTTON_RIGHT,
        .position = {.x = 12, .y = 34},
        .modifiers = RC_MODIFIER_ALT
    });
    RC_CHECK(in.button, ==, RC_MOUSE_BUTTON_RIGHT);
    RC_CHECK_TRUE(rc_vec2i_is_equal(in.position, rc_vec2i_make(12, 34)));
    RC_CHECK(in.modifiers, ==, RC_MODIFIER_ALT);

    rc_app_loop_event(&loop, &(rc_app_event) {.type = RC_APP_EVENT_TYPE_MOUSE_WHEEL, .wheel = {.x = 0.0f, .y = -1.5f}});
    RC_CHECK(in.wheel.y, ==, -1.5f);
}


RC_TEST(loop, input_with_no_callback_brings_no_render)
{
    recorder r = {.next = RC_APP_NEXT_EVENT};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);

    // The recorder hears key downs only
    rc_app_loop_event(&loop, &(rc_app_event) {.type = RC_APP_EVENT_TYPE_MOUSE_MOVE});
    rc_app_loop_event(&loop, &(rc_app_event) {.type = RC_APP_EVENT_TYPE_FOCUS_LOST});
    RC_CHECK_FALSE(rc_app_loop_is_frame_due(&loop));
    rc_app_loop_event(&loop, &(rc_app_event) {.type = RC_APP_EVENT_TYPE_KEY_DOWN});
    RC_CHECK_TRUE(rc_app_loop_is_frame_due(&loop));
}


RC_TEST(loop, being_shown_brings_a_render_without_a_callback)
{
    recorder r = {.next = RC_APP_NEXT_EVENT};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    rc_app_loop_event(&loop, &(rc_app_event) {.type = RC_APP_EVENT_TYPE_SHOWN});
    RC_CHECK_TRUE(rc_app_loop_is_frame_due(&loop));

    // It wakes the app as input does, with the time asleep never updated
    rc_app_loop_frame(&loop, 5000 * MS, window);
    RC_CHECK(r.updates, ==, 2u);
    RC_CHECK(r.elapsed, ==, 0ull);
}


RC_TEST(loop, being_hidden_brings_no_render)
{
    recorder r = {.next = RC_APP_NEXT_EVENT};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0, window);
    rc_app_loop_event(&loop, &(rc_app_event) {.type = RC_APP_EVENT_TYPE_HIDDEN});
    RC_CHECK_FALSE(rc_app_loop_is_frame_due(&loop));
    rc_app_loop_event(&loop, &(rc_app_event) {.type = RC_APP_EVENT_TYPE_SHOWN});
    RC_CHECK_TRUE(rc_app_loop_is_frame_due(&loop));
}
