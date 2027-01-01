# ---- examples ----

# WebGPU's samples in C (https://webgpu.github.io/webgpu-samples), and text, which is our own, one
# directory each. Natively each is a program; on wasm each is a page under
# <build>/site/examples/<name>/, beside lowpoly's page in <build>/site, so tools/serve_site.sh
# serves both and CI publishes both.

if(RICHC_WASM)
    set(RICHC_EXAMPLES_SITE_DIR ${CMAKE_BINARY_DIR}/site/examples)
    set(RICHC_EXAMPLES_SITE_FILES)

    # Copy source to the site's file, as part of the examples' site.
    function(rc_example_site_file source file)
        add_custom_command(
            OUTPUT ${RICHC_EXAMPLES_SITE_DIR}/${file}
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${source} ${RICHC_EXAMPLES_SITE_DIR}/${file}
            DEPENDS ${source}
            VERBATIM)
        set(RICHC_EXAMPLES_SITE_FILES ${RICHC_EXAMPLES_SITE_FILES} ${RICHC_EXAMPLES_SITE_DIR}/${file} PARENT_SCOPE)
    endfunction()
endif()

# The example called name, titled title, from its directory's name.c, whose RC_MAIN is its entry
# point, and any WGSL files after SHADERS, given by their paths from its directory. What samples
# share is in meshes/ and shaders/, as it is in WebGPU's.
function(rc_add_example name title)
    cmake_parse_arguments(PARSE_ARGV 2 RC_EXAMPLE "" "" "SHADERS")
    add_executable(${name} ${name}/${name}.c)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(${name} PRIVATE richc_app)
    if(RC_EXAMPLE_SHADERS)
        list(TRANSFORM RC_EXAMPLE_SHADERS PREPEND ${name}/)
        rc_add_shaders(${name} ${RC_EXAMPLE_SHADERS})
    endif()

    if(RICHC_WASM)
        set(directory ${RICHC_EXAMPLES_SITE_DIR}/${name})
        set_target_properties(${name} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${directory})
        if(RICHC_WASM_THREADS)
            set_target_properties(${name} PROPERTIES OUTPUT_NAME ${name}-threads)
        endif()

        # The page, with the example's name and title
        set(RICHC_EXAMPLE_NAME ${name})
        set(RICHC_EXAMPLE_TITLE ${title})
        configure_file(web/index.html.in ${directory}/index.html @ONLY)
    endif()
endfunction()

rc_add_example(hello_triangle "Hello triangle" SHADERS triangle.vert.wgsl red.frag.wgsl)
rc_add_example(rotating_cube "Rotating cube" SHADERS ../shaders/basic.vert.wgsl vertexPositionColor.frag.wgsl)
rc_add_example(text "Text" SHADERS atlas.wgsl)
rc_add_example(textured_cube "Textured cube" SHADERS ../shaders/basic.vert.wgsl sampleTextureMixColor.frag.wgsl)

# The script every page loads, and richc's scripts, which it imports from richc/. Text has Roboto
# in it, so the font's licence goes beside it.
if(RICHC_WASM)
    rc_example_site_file(${CMAKE_CURRENT_SOURCE_DIR}/web/example.js example.js)
    get_target_property(RICHC_ROBOTO_LICENSE richc_app RICHC_ROBOTO_LICENSE)
    rc_example_site_file(${RICHC_ROBOTO_LICENSE} text/Roboto-LICENSE.txt)
    get_target_property(RICHC_CORE_WEB_FILES richc RICHC_WEB_FILES)
    get_target_property(RICHC_APP_WEB_FILES richc_app RICHC_WEB_FILES)
    foreach(source ${RICHC_CORE_WEB_FILES} ${RICHC_APP_WEB_FILES})
        get_filename_component(file ${source} NAME)
        rc_example_site_file(${source} richc/${file})
    endforeach()

    add_custom_target(richc_examples_site ALL DEPENDS ${RICHC_EXAMPLES_SITE_FILES})
endif()
