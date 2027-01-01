# ---- app test executable ----

# Tests for what needs no window: the platform code is checked by running it. The gfx tests draw on
# a device with no window, and skip where there is no GL (src/gfx/headless.h).
add_executable(richc_app_test
    main.c
    test_font.c
    test_gfx.c
    test_gfx_blend.c
    test_gfx_dimensions.c
    test_gfx_text.c
    test_gfx_texture.c
    test_image.c
    test_keys.c
    test_loop.c
    test_sdf.c
    test_text.c
    test_ttf.c
)
rc_add_shaders(richc_app_test shaders/blend.wgsl shaders/dimensions.wgsl shaders/solid.wgsl shaders/texture.wgsl)

# The tests reach richc_app's private headers
target_include_directories(richc_app_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_link_libraries(richc_app_test PRIVATE richc_app richc_test)

# ---- run tests as a post-build step ----

richc_run_tests(richc_app_test "Running richc app tests")
