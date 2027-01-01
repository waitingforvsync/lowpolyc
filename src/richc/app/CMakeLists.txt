# ---- app library ----

add_library(richc_app STATIC
    src/keys.c
    src/loop.c
    src/font/font.c
    src/font/roboto.c
    src/font/sdf.c
    src/font/ttf.c
    src/gfx/text.c
    src/gfx/text_renderer.c
    src/image/image.c
    include/richc/app/app.h
    include/richc/app/keys.h
    include/richc/font/font.h
    include/richc/font/roboto.h
    include/richc/gfx/gfx.h
    include/richc/gfx/text.h
    include/richc/image/image.h
    src/keys.h
    src/loop.h
    src/font/sdf.h
    src/font/ttf.h
    src/gfx/present.h
    src/gfx/recorded.h
    src/platform/gl_context.h
)

target_include_directories(richc_app
    PUBLIC  include
    PRIVATE src)

# The built-in font's bytes, which src/font/roboto.c includes
set(RICHC_ROBOTO ${CMAKE_CURRENT_SOURCE_DIR}/fonts/Roboto-Regular.ttf)
set(RICHC_ROBOTO_BYTES ${CMAKE_CURRENT_BINARY_DIR}/fonts/Roboto-Regular.ttf.inc)
add_custom_command(
    OUTPUT ${RICHC_ROBOTO_BYTES}
    COMMAND ${CMAKE_COMMAND} -DINPUT=${RICHC_ROBOTO} -DOUTPUT=${RICHC_ROBOTO_BYTES} -P ${CMAKE_CURRENT_SOURCE_DIR}/fonts/embed.cmake
    DEPENDS ${RICHC_ROBOTO} ${CMAKE_CURRENT_SOURCE_DIR}/fonts/embed.cmake
    COMMENT "Embedding Roboto"
    VERBATIM)
target_sources(richc_app PRIVATE ${RICHC_ROBOTO_BYTES})
target_include_directories(richc_app PRIVATE ${CMAKE_CURRENT_BINARY_DIR})

# The font's licence, which a site with the font in it must have too
set_property(TARGET richc_app PROPERTY RICHC_ROBOTO_LICENSE ${CMAKE_CURRENT_SOURCE_DIR}/fonts/Roboto-LICENSE.txt)

# gfx.h makes shader modules from richc_shader's packages
target_link_libraries(richc_app PUBLIC richc richc_shader)
rc_add_shaders(richc_app src/gfx/text.wgsl)

# One platform per target, chosen here rather than by #if
if(RICHC_WASM)
    target_sources(richc_app PRIVATE
        src/gfx/gl/backend.h
        src/gfx/gl/commands.c
        src/gfx/gl/format.c
        src/gfx/gl/gfx.c
        src/gfx/gl/gl.h
        src/gfx/gl/pipeline.c
        src/gfx/gl/present.c
        src/gfx/gl/texture.c
        src/platform/wasm/app.c
        src/platform/wasm/gl_context.c)

    # The page scripts that supply the module's imports. The app's own page copies them into
    # its site, under richc/.
    set_property(TARGET richc_app PROPERTY RICHC_WEB_FILES
        ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/wasm/app.js
        ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/wasm/gl.js
        ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/wasm/run.js)
elseif(UNIX AND NOT APPLE)
    find_package(X11 REQUIRED)

    # Just EGL: FindOpenGL wants libOpenGL as well, which we never use
    find_path(RICHC_EGL_INCLUDE_DIR EGL/egl.h REQUIRED)
    find_library(RICHC_EGL_LIBRARY EGL REQUIRED)
    target_include_directories(richc_app PRIVATE ${RICHC_EGL_INCLUDE_DIR})
    target_sources(richc_app PRIVATE
        src/gfx/gl/backend.h
        src/gfx/gl/commands.c
        src/gfx/gl/format.c
        src/gfx/gl/gfx.c
        src/gfx/gl/gl.c
        src/gfx/gl/gl.h
        src/gfx/gl/pipeline.c
        src/gfx/gl/present.c
        src/gfx/gl/texture.c
        src/platform/x11/app.c
        src/platform/x11/gl_context.c
        src/platform/x11/x11.h)
    if(NOT X11_Xext_FOUND)
        message(FATAL_ERROR "richc_app needs libXext, for the sync extension: on Ubuntu, libxext-dev")
    endif()
    target_link_libraries(richc_app PRIVATE X11::X11 X11::Xext ${RICHC_EGL_LIBRARY})
elseif(WIN32)
    # Not written yet: the stub stops the build with an #error
    target_sources(richc_app PRIVATE src/platform/win32/app.c)
elseif(APPLE)
    # Not written yet: the stub stops the build with an #error
    target_sources(richc_app PRIVATE src/platform/cocoa/app.c)
else()
    message(FATAL_ERROR "richc_app has no platform for ${CMAKE_SYSTEM_NAME} yet: configure with RICHC_BUILD_APP=OFF")
endif()

if(RICHC_BUILD_TESTS)
    add_subdirectory(test)
endif()

option(RICHC_BUILD_EXAMPLES "Build the richc app examples" ON)
if(RICHC_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
