// test_loop.c
//
// Tests for the frame loop's timing, which every platform shares (src/loop.c).

#include "loop.h"

#include "richc/test.h"

// Nanoseconds in a millisecond, as a uint64_t so times of more than two seconds fit
#define MS 1000000ull

// What the callbacks saw, and what update returns next.
typedef struct recorder {
    rc_app_loop *loop;

    uint32_t events;
    uint32_t updates;
    uint32_t renders;
    uint64_t elapsed;     // the last update's, and their total
    uint64_t total_elapsed;
    float fraction;       // the last render's

    uint64_t sleep;              // what update returns
    uint32_t quit_after;         // quit in this update (counting from 1), or 0
    bool quit_in_event;          // quit in every event
    bool quit_in_render;         // quit in every render
} recorder;


static void record_event(void *user, const rc_app_event *event)
{
    recorder *r = user;

    (void)event;
    r->events++;
    if (r->quit_in_event) {
        rc_app_loop_quit(r->loop, 4);
    }
}


static uint64_t record_update(void *user, uint64_t elapsed)
{
    recorder *r = user;

    r->updates++;
    r->elapsed = elapsed;
    r->total_elapsed += elapsed;
    if (r->updates == r->quit_after) {
        rc_app_loop_quit(r->loop, 3);
    }

    return r->sleep;
}


static void record_render(void *user, float fraction)
{
    recorder *r = user;

    r->renders++;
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
        .event = record_event,
        .update = record_update,
        .render = record_render
    });
}


RC_TEST(loop, first_frame_is_due_at_once)
{
    recorder r = {.sleep = RC_APP_UNTIL_EVENT};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    RC_CHECK(rc_app_loop_wait(&loop, 5 * MS), ==, 0ull);

    // One update before the first render, with nothing elapsed
    rc_app_loop_frame(&loop, 5 * MS);
    RC_CHECK(r.updates, ==, 1u);
    RC_CHECK(r.elapsed, ==, 0ull);
    RC_CHECK(r.renders, ==, 1u);
    RC_CHECK(r.fraction, ==, 1.0f);
}


RC_TEST(loop, lockstep_updates_by_the_time_between_frames)
{
    recorder r = {.sleep = 0};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 100 * MS);

    // Asking for no sleep, the next frame is due at the next refresh
    RC_CHECK(rc_app_loop_wait(&loop, 100 * MS), ==, 0ull);
    rc_app_loop_frame(&loop, 116 * MS);
    rc_app_loop_frame(&loop, 133 * MS);
    RC_CHECK(r.updates, ==, 3u);
    RC_CHECK(r.renders, ==, 3u);
    RC_CHECK(r.elapsed, ==, 17u * MS);
    RC_CHECK(r.total_elapsed, ==, 33u * MS);
    RC_CHECK(r.fraction, ==, 1.0f);
}


RC_TEST(loop, sleeps_until_an_event)
{
    recorder r = {.sleep = RC_APP_UNTIL_EVENT};
    rc_app_loop loop = recording_loop(&r, 0);
    rc_app_event key = {.type = RC_APP_EVENT_TYPE_KEY_DOWN};

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);
    RC_CHECK(rc_app_loop_wait(&loop, 0), ==, RC_APP_UNTIL_EVENT);
    RC_CHECK(rc_app_loop_wait(&loop, 1000000 * MS), ==, RC_APP_UNTIL_EVENT);

    // An event goes to the app, and a frame is due at once
    rc_app_loop_event(&loop, &key);
    RC_CHECK(r.events, ==, 1u);
    RC_CHECK(rc_app_loop_wait(&loop, 10 * MS), ==, 0ull);

    // Several events before the frame share it
    rc_app_loop_event(&loop, &key);
    rc_app_loop_frame(&loop, 20 * MS);
    RC_CHECK(r.events, ==, 2u);
    RC_CHECK(r.updates, ==, 2u);
    RC_CHECK(r.renders, ==, 2u);
    RC_CHECK(r.elapsed, ==, 20u * MS);
    RC_CHECK(rc_app_loop_wait(&loop, 30 * MS), ==, RC_APP_UNTIL_EVENT);
}


RC_TEST(loop, redraw_brings_a_frame)
{
    recorder r = {.sleep = RC_APP_UNTIL_EVENT};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);
    rc_app_loop_redraw(&loop);
    RC_CHECK(rc_app_loop_wait(&loop, 5 * MS), ==, 0ull);
    rc_app_loop_frame(&loop, 5 * MS);
    RC_CHECK(r.renders, ==, 2u);
    RC_CHECK(r.events, ==, 0u);
    RC_CHECK(rc_app_loop_wait(&loop, 5 * MS), ==, RC_APP_UNTIL_EVENT);
}


RC_TEST(loop, sleeps_for_the_time_asked)
{
    recorder r = {.sleep = 530 * MS};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 1000 * MS);
    RC_CHECK(rc_app_loop_wait(&loop, 1000 * MS), ==, 530u * MS);
    RC_CHECK(rc_app_loop_wait(&loop, 1200 * MS), ==, 330u * MS);
    RC_CHECK(rc_app_loop_wait(&loop, 1530 * MS), ==, 0ull);
    RC_CHECK(rc_app_loop_wait(&loop, 9000 * MS), ==, 0ull);

    // The update covers the whole sleep, past the catch-up limit, and a late wake too
    rc_app_loop_frame(&loop, 1540 * MS);
    RC_CHECK(r.elapsed, ==, 540u * MS);
}


RC_TEST(loop, an_event_ends_a_timed_sleep_early)
{
    recorder r = {.sleep = 530 * MS};
    rc_app_loop loop = recording_loop(&r, 0);
    rc_app_event key = {.type = RC_APP_EVENT_TYPE_KEY_DOWN};

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);
    rc_app_loop_event(&loop, &key);
    RC_CHECK(rc_app_loop_wait(&loop, 100 * MS), ==, 0ull);
    rc_app_loop_frame(&loop, 100 * MS);
    RC_CHECK(r.elapsed, ==, 100u * MS);

    // The new sleep counts from the new frame
    RC_CHECK(rc_app_loop_wait(&loop, 100 * MS), ==, 530u * MS);
}


RC_TEST(loop, lockstep_elapsed_is_capped_after_a_stall)
{
    recorder r = {.sleep = 0};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);
    rc_app_loop_frame(&loop, 10000 * MS);
    RC_CHECK(r.elapsed, ==, RC_APP_MAX_CATCH_UP);

    // Woken by an event from a sleep until one, the sleep asked for nothing
    r.sleep = RC_APP_UNTIL_EVENT;
    rc_app_loop_frame(&loop, 10010 * MS);
    rc_app_loop_redraw(&loop);
    rc_app_loop_frame(&loop, 60000 * MS);
    RC_CHECK(r.elapsed, ==, RC_APP_MAX_CATCH_UP);

    // Beyond a timed sleep, the limit is on top of it
    r.sleep = 2000 * MS;
    rc_app_loop_frame(&loop, 61000 * MS);
    rc_app_loop_frame(&loop, 70000 * MS);
    RC_CHECK(r.elapsed, ==, 2000u * MS + RC_APP_MAX_CATCH_UP);
}


RC_TEST(loop, a_huge_sleep_does_not_overflow)
{
    recorder r = {.sleep = RC_APP_UNTIL_EVENT - 1};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 1000 * MS);
    RC_CHECK(rc_app_loop_wait(&loop, 2000 * MS), ==, RC_APP_UNTIL_EVENT - 1 - 1000u * MS);
    rc_app_loop_redraw(&loop);
    rc_app_loop_frame(&loop, 5000 * MS);
    RC_CHECK(r.elapsed, ==, 4000u * MS);
}


RC_TEST(loop, fixed_steps_catch_up_and_give_the_fraction)
{
    recorder r = {.sleep = 0};
    rc_app_loop loop = recording_loop(&r, 10 * MS);

    r.loop = &loop;

    // The first frame takes one step, and draws from its start
    rc_app_loop_frame(&loop, 0);
    RC_CHECK(r.updates, ==, 1u);
    RC_CHECK(r.elapsed, ==, 10u * MS);
    RC_CHECK(r.fraction, ==, 0.0f);

    // 25 ms later, two more steps are due, with half a step left over
    rc_app_loop_frame(&loop, 25 * MS);
    RC_CHECK(r.updates, ==, 3u);
    RC_CHECK(r.fraction, ==, 0.5f);

    // 4 ms more is still within the step, so no update, but render still runs
    rc_app_loop_frame(&loop, 29 * MS);
    RC_CHECK(r.updates, ==, 3u);
    RC_CHECK(r.renders, ==, 3u);
    RC_CHECK(r.fraction, ~=, 0.9f);

    // 1 ms more completes it
    rc_app_loop_frame(&loop, 30 * MS);
    RC_CHECK(r.updates, ==, 4u);
    RC_CHECK(r.fraction, ==, 0.0f);
    RC_CHECK(r.total_elapsed, ==, 40u * MS);
}


RC_TEST(loop, fixed_steps_drop_a_stall)
{
    recorder r = {.sleep = 0};
    rc_app_loop loop = recording_loop(&r, 10 * MS);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);
    rc_app_loop_frame(&loop, 5000 * MS);

    // The first step, then a quarter of a second's worth
    RC_CHECK(r.updates, ==, 1u + 25u);
}


RC_TEST(loop, fixed_steps_catch_up_a_timed_sleep)
{
    recorder r = {.sleep = 500 * MS};
    rc_app_loop loop = recording_loop(&r, 10 * MS);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);
    RC_CHECK(rc_app_loop_wait(&loop, 0), ==, 500u * MS);
    rc_app_loop_frame(&loop, 500 * MS);
    RC_CHECK(r.updates, ==, 1u + 50u);
}


RC_TEST(loop, no_update_renders_every_refresh)
{
    recorder r = {0};
    rc_app_loop loop = rc_app_loop_make(&(rc_app_desc) {.user = &r, .render = record_render});

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);
    RC_CHECK(rc_app_loop_wait(&loop, 0), ==, 0ull);
    rc_app_loop_frame(&loop, 16 * MS);
    RC_CHECK(r.renders, ==, 2u);
    RC_CHECK(r.fraction, ==, 1.0f);
}


RC_TEST(loop, no_callbacks_at_all)
{
    rc_app_loop loop = rc_app_loop_make(&(rc_app_desc) {0});
    rc_app_event key = {.type = RC_APP_EVENT_TYPE_KEY_DOWN};

    rc_app_loop_init(&loop);
    rc_app_loop_event(&loop, &key);
    rc_app_loop_frame(&loop, 0);
    rc_app_loop_deinit(&loop);
    RC_CHECK(rc_app_loop_wait(&loop, 0), ==, 0ull);
}


RC_TEST(loop, quitting_in_update_skips_render)
{
    recorder r = {.sleep = 0, .quit_after = 2};
    rc_app_loop loop = recording_loop(&r, 0);
    rc_app_event key = {.type = RC_APP_EVENT_TYPE_KEY_DOWN};

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);
    rc_app_loop_frame(&loop, 16 * MS);
    RC_CHECK(r.updates, ==, 2u);
    RC_CHECK(r.renders, ==, 1u);
    RC_CHECK_TRUE(loop.quit);
    RC_CHECK(loop.status, ==, 3);

    // Then nothing more: no frames due, no events, no updates
    RC_CHECK(rc_app_loop_wait(&loop, 32 * MS), ==, RC_APP_UNTIL_EVENT);
    rc_app_loop_event(&loop, &key);
    rc_app_loop_frame(&loop, 32 * MS);
    RC_CHECK(r.events, ==, 0u);
    RC_CHECK(r.updates, ==, 2u);
    RC_CHECK(r.renders, ==, 1u);
}


RC_TEST(loop, quitting_stops_fixed_steps)
{
    recorder r = {.sleep = 0, .quit_after = 3};
    rc_app_loop loop = recording_loop(&r, 10 * MS);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);
    rc_app_loop_frame(&loop, 100 * MS);
    RC_CHECK(r.updates, ==, 3u);
    RC_CHECK(r.renders, ==, 1u);
}


RC_TEST(loop, quitting_before_the_first_frame)
{
    recorder r = {0};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_quit(&loop, 1);
    RC_CHECK(rc_app_loop_wait(&loop, 0), ==, RC_APP_UNTIL_EVENT);
    rc_app_loop_frame(&loop, 0);
    RC_CHECK(r.updates, ==, 0u);
    RC_CHECK(r.renders, ==, 0u);

    // The first status stands
    rc_app_loop_quit(&loop, 2);
    RC_CHECK(loop.status, ==, 1);
}


RC_TEST(loop, fixed_steps_when_an_event_ends_a_timed_sleep)
{
    recorder r = {.sleep = 500 * MS};
    rc_app_loop loop = recording_loop(&r, 10 * MS);
    rc_app_event key = {.type = RC_APP_EVENT_TYPE_KEY_DOWN};

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);
    rc_app_loop_event(&loop, &key);
    RC_CHECK(rc_app_loop_wait(&loop, 35 * MS), ==, 0ull);
    rc_app_loop_frame(&loop, 35 * MS);

    // Three steps were due, and half of the next has passed
    RC_CHECK(r.updates, ==, 1u + 3u);
    RC_CHECK(r.renders, ==, 2u);
    RC_CHECK(r.fraction, ==, 0.5f);
}


RC_TEST(loop, fixed_steps_drop_a_stall_beyond_a_timed_sleep)
{
    recorder r = {.sleep = 500 * MS};
    rc_app_loop loop = recording_loop(&r, 10 * MS);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);
    rc_app_loop_frame(&loop, 5000 * MS);

    // The sleep and a quarter of a second more: 75 steps
    RC_CHECK(r.updates, ==, 1u + 75u);
}


RC_TEST(loop, fixed_steps_sleep_until_an_event)
{
    recorder r = {.sleep = RC_APP_UNTIL_EVENT};
    rc_app_loop loop = recording_loop(&r, 10 * MS);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);
    RC_CHECK(rc_app_loop_wait(&loop, 1000 * MS), ==, RC_APP_UNTIL_EVENT);

    // Shown again a minute later, the steps catch up only a quarter of a second
    rc_app_loop_redraw(&loop);
    RC_CHECK(rc_app_loop_wait(&loop, 60000 * MS), ==, 0ull);
    rc_app_loop_frame(&loop, 60000 * MS);
    RC_CHECK(r.updates, ==, 1u + 25u);
    RC_CHECK(r.renders, ==, 2u);
}


RC_TEST(loop, fraction_stays_within_0_and_1)
{
    recorder r = {.sleep = 0};
    uint64_t interval = 33333333;
    rc_app_loop loop = recording_loop(&r, interval);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);

    // A nanosecond short of a step rounds to 1 as a float, but never past it
    rc_app_loop_frame(&loop, interval - 1);
    RC_CHECK(r.updates, ==, 1u);
    RC_CHECK(r.fraction, <=, 1.0f);
    RC_CHECK(r.fraction, >, 0.99f);
}


RC_TEST(loop, quitting_in_event_stops_everything)
{
    recorder r = {.sleep = 0, .quit_in_event = true};
    rc_app_loop loop = recording_loop(&r, 0);
    rc_app_event key = {.type = RC_APP_EVENT_TYPE_KEY_DOWN};

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);
    rc_app_loop_event(&loop, &key);
    rc_app_loop_event(&loop, &key);
    RC_CHECK(r.events, ==, 1u);
    RC_CHECK(loop.status, ==, 4);
    RC_CHECK(rc_app_loop_wait(&loop, 16 * MS), ==, RC_APP_UNTIL_EVENT);
    rc_app_loop_frame(&loop, 16 * MS);
    RC_CHECK(r.updates, ==, 1u);
    RC_CHECK(r.renders, ==, 1u);
}


RC_TEST(loop, quitting_in_render_stops_the_next_frame)
{
    recorder r = {.sleep = 0, .quit_in_render = true};
    rc_app_loop loop = recording_loop(&r, 0);

    r.loop = &loop;
    rc_app_loop_frame(&loop, 0);
    RC_CHECK(r.renders, ==, 1u);
    RC_CHECK(loop.status, ==, 5);
    RC_CHECK(rc_app_loop_wait(&loop, 16 * MS), ==, RC_APP_UNTIL_EVENT);
    rc_app_loop_frame(&loop, 16 * MS);
    RC_CHECK(r.updates, ==, 1u);
    RC_CHECK(r.renders, ==, 1u);
}
