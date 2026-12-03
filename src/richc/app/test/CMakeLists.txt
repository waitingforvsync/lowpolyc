# ---- app test executable ----

# Tests for what needs no window or GPU: the platform code is checked by running it.
add_executable(richc_app_test
    main.c
    test_font.c
    test_image.c
    test_keys.c
    test_loop.c
    test_sdf.c
    test_ttf.c
)

# The tests reach richc_app's private headers
target_include_directories(richc_app_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_link_libraries(richc_app_test PRIVATE richc_app richc_test)

# Bundled fixtures are staged next to the test binary, before the tests run
add_custom_command(
    TARGET richc_app_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/data
        $<TARGET_FILE_DIR:richc_app_test>/data
    VERBATIM
)

# ---- run tests as a post-build step ----

richc_run_tests(richc_app_test "Running richc app tests")
