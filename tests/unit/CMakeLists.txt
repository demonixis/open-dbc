include(doctest)

set(ENGINE_SRC_DIR ${CMAKE_SOURCE_DIR}/src)

add_executable(test_language_profile test_language_profile.cpp)
target_link_libraries(test_language_profile PRIVATE doctest_with_main dbc_language)
doctest_discover_tests(test_language_profile PROPERTIES LABELS "unit-language")

add_executable(test_language_catalogue test_language_catalogue.cpp)
target_compile_definitions(test_language_catalogue PRIVATE TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(test_language_catalogue PRIVATE doctest_with_main dbc_language)
doctest_discover_tests(test_language_catalogue PROPERTIES LABELS "unit-language-qualification")

find_package(Threads REQUIRED)
add_executable(test_frontend test_frontend.cpp)
target_compile_definitions(test_frontend PRIVATE TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(test_frontend PRIVATE doctest_with_main opendbc_vm Threads::Threads)
doctest_discover_tests(test_frontend PROPERTIES LABELS "unit-language-frontend-qualification")

add_executable(test_vm test_vm.cpp)
target_compile_definitions(test_vm PRIVATE TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(test_vm PRIVATE doctest_with_main opendbc_vm)
doctest_discover_tests(test_vm PROPERTIES LABELS "unit-language-vm")

if(NOT ANDROID AND NOT IOS)
    add_executable(test_studio_language
        test_studio_language.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/i18n.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/dba/code_outline.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/dba/command_database.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/dba/completion.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/dba/reference.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/dba/source_symbols.cpp
    )
    target_include_directories(test_studio_language PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src)
    target_link_libraries(test_studio_language PRIVATE doctest_with_main dbc_language)
    doctest_discover_tests(test_studio_language PROPERTIES LABELS "unit-language-studio")

    add_executable(test_studio_editor
        test_studio_editor.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/i18n.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/dba/code_outline.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/dba/command_database.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/dba/completion.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/dba/source_symbols.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/dba/language.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/dba/reference.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/panels/completion_popup.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/panels/editor_panel.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/text_encoding.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/recovery.cpp
    )
    target_include_directories(test_studio_editor PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src)
    target_link_libraries(test_studio_editor PRIVATE doctest_with_main dbc_language imgui_texteditor
        nlohmann_json::nlohmann_json)
    doctest_discover_tests(test_studio_editor PROPERTIES LABELS "unit-studio")

    add_executable(test_studio_i18n
        test_studio_i18n.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/i18n.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/locales.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/theme.cpp
    )
    add_dependencies(test_studio_i18n opendbc_studio_locales opendbc_studio_fonts)
    target_include_directories(test_studio_i18n PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src
                               ${CMAKE_BINARY_DIR}/tools/studio/generated)
    target_compile_definitions(test_studio_i18n PRIVATE TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_link_libraries(test_studio_i18n PRIVATE doctest_with_main dbc_engine imgui nlohmann_json::nlohmann_json)
    doctest_discover_tests(test_studio_i18n PROPERTIES LABELS "unit-studio")

    add_executable(test_studio_theme
        test_studio_theme.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/theme.cpp
    )
    add_dependencies(test_studio_theme opendbc_studio_fonts)
    target_include_directories(test_studio_theme PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src
                               ${CMAKE_BINARY_DIR}/tools/studio/generated)
    target_link_libraries(test_studio_theme PRIVATE doctest_with_main dbc_engine imgui)
    doctest_discover_tests(test_studio_theme PROPERTIES LABELS "unit-studio")

    add_executable(test_studio_scene
        test_studio_scene.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_codegen.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_document.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_integration.cpp
    )
    target_include_directories(test_studio_scene PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src)
    target_compile_definitions(test_studio_scene PRIVATE TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_link_libraries(test_studio_scene PRIVATE doctest_with_main dbc_language glm::glm)
    doctest_discover_tests(test_studio_scene PROPERTIES LABELS "unit-studio")

    add_executable(test_studio_scene_capture
        test_studio_scene_capture.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/i18n.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_capture.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_codegen.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_document.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_patch.cpp
    )
    target_include_directories(test_studio_scene_capture PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src)
    target_link_libraries(test_studio_scene_capture PRIVATE doctest_with_main dbc_interpreter glm::glm)
    doctest_discover_tests(test_studio_scene_capture PROPERTIES LABELS "unit-studio")

    add_executable(test_studio_scene_render
        test_studio_scene_render.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/i18n.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/gpu_texture.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/heightmap.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_document.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_geometry.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_renderer.cpp
    )
    add_dependencies(test_studio_scene_render opendbc_scene_shaders)
    target_include_directories(test_studio_scene_render PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src
                               ${CMAKE_BINARY_DIR}/tools/studio/generated)
    target_compile_definitions(test_studio_scene_render PRIVATE TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
                               TEST_OUTPUT_DIR="${CMAKE_BINARY_DIR}/tests")
    target_link_libraries(test_studio_scene_render PRIVATE doctest_with_main dbc_engine dbc_language)
    doctest_discover_tests(test_studio_scene_render PROPERTIES LABELS "unit-studio")

    add_executable(test_studio_scene_view
        test_studio_scene_view.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/gpu_texture.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/i18n.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/locales.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/media_catalogue.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/panels/scene_assets.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/panels/scene_editor.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/panels/scene_inspector.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/panels/scene_paint.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/panels/scene_sculpt.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/panels/scene_viewport.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/heightmap.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_capture.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_codegen.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_document.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_geometry.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_integration.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_patch.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/scene/scene_renderer.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/theme.cpp
    )
    add_dependencies(test_studio_scene_view opendbc_scene_shaders opendbc_studio_locales opendbc_studio_fonts)
    target_include_directories(test_studio_scene_view PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src
                               ${CMAKE_BINARY_DIR}/tools/studio/generated)
    target_compile_definitions(test_studio_scene_view PRIVATE TEST_OUTPUT_DIR="${CMAKE_BINARY_DIR}/tests")
    target_link_libraries(test_studio_scene_view PRIVATE doctest_with_main dbc_engine dbc_language imguizmo
        nlohmann_json::nlohmann_json)
    doctest_discover_tests(test_studio_scene_view PROPERTIES LABELS "unit-studio")

    add_executable(test_studio_media
        test_studio_media.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/i18n.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/media_catalogue.cpp
    )
    target_include_directories(test_studio_media PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src ${ENGINE_SRC_DIR})
    target_link_libraries(test_studio_media PRIVATE doctest_with_main)
    doctest_discover_tests(test_studio_media PROPERTIES LABELS "unit-studio")

    add_executable(test_studio_run_plan
        test_studio_run_plan.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/active_run_planner.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/i18n.cpp
    )
    target_include_directories(test_studio_run_plan PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src)
    target_link_libraries(test_studio_run_plan PRIVATE doctest_with_main dbc_interpreter)
    doctest_discover_tests(test_studio_run_plan PROPERTIES LABELS "unit-studio")

    add_executable(test_apple_sandbox test_apple_sandbox.cpp)
    target_include_directories(test_apple_sandbox PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src ${ENGINE_SRC_DIR})
    target_link_libraries(test_apple_sandbox PRIVATE doctest_with_main dbc_interpreter)
    doctest_discover_tests(test_apple_sandbox PROPERTIES LABELS "unit-studio;unit-cli")

    add_executable(test_sandbox_guards
        test_sandbox_guards.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/systems/dll_system.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/i18n.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/paths.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/workspace.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/process_runner.cpp
    )
    target_include_directories(test_sandbox_guards PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src ${ENGINE_SRC_DIR})
    target_compile_definitions(test_sandbox_guards PRIVATE
        OPENDBC_SANDBOXED=1
        OPENDBC_MAC_APP_STORE=1
        DBC_STUDIO_SANDBOXED=1
    )
    target_link_libraries(test_sandbox_guards PRIVATE doctest_with_main SDL3::SDL3)
    doctest_discover_tests(test_sandbox_guards PROPERTIES LABELS "unit-studio")
endif()

# --- Test: engine math ---
add_executable(test_engine_math test_engine_math.cpp)
target_include_directories(test_engine_math PRIVATE ${ENGINE_SRC_DIR})
target_link_libraries(test_engine_math PRIVATE doctest_with_main dbc_engine)
doctest_discover_tests(test_engine_math PROPERTIES LABELS "unit")

add_executable(test_renderer test_renderer.cpp)
target_include_directories(test_renderer PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_renderer PRIVATE doctest_with_main dbc_engine)
dbc_enable_warnings(test_renderer)
doctest_discover_tests(test_renderer PROPERTIES LABELS "unit-renderer")

# --- Test: collision math ---
add_executable(test_collision_math test_collision_math.cpp)
target_include_directories(test_collision_math PRIVATE ${ENGINE_SRC_DIR})
target_link_libraries(test_collision_math PRIVATE doctest_with_main dbc_engine)
doctest_discover_tests(test_collision_math PROPERTIES LABELS "unit")

add_executable(test_bsp_world test_bsp_world.cpp)
target_compile_definitions(test_bsp_world PRIVATE TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_bsp_world PRIVATE ${ENGINE_SRC_DIR})
target_link_libraries(test_bsp_world PRIVATE doctest_with_main dbc_engine)
doctest_discover_tests(test_bsp_world PROPERTIES LABELS "unit")

add_executable(test_triangle_order test_triangle_order.cpp)
target_include_directories(test_triangle_order PRIVATE ${ENGINE_SRC_DIR})
target_link_libraries(test_triangle_order PRIVATE doctest_with_main dbc_engine)
doctest_discover_tests(test_triangle_order PROPERTIES LABELS "unit")

add_executable(test_terrain_mesh test_terrain_mesh.cpp)
target_include_directories(test_terrain_mesh PRIVATE ${ENGINE_SRC_DIR})
target_link_libraries(test_terrain_mesh PRIVATE doctest_with_main dbc_engine)
doctest_discover_tests(test_terrain_mesh PROPERTIES LABELS "unit")

# --- Test: typed engine builtins ---
add_executable(test_engine_builtins test_engine_builtins.cpp)
target_compile_definitions(test_engine_builtins PRIVATE TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(test_engine_builtins PRIVATE doctest_with_main dbc_interpreter)
# Thousands of test cases exceed the default section limit of an MSVC object file.
target_compile_options(test_engine_builtins PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/bigobj>)
doctest_discover_tests(test_engine_builtins PROPERTIES LABELS "unit")

# --- Test: Jolt physics through the ODE forms ---
add_executable(test_physics test_physics.cpp)
target_link_libraries(test_physics PRIVATE doctest_with_main dbc_interpreter)
doctest_discover_tests(test_physics PROPERTIES LABELS "unit")

if(WIN32)
    add_executable(test_video_decoder test_video_decoder_windows.cpp
                   ${CMAKE_SOURCE_DIR}/src/engine/systems/video_decoder_media_foundation.cpp)
    target_include_directories(test_video_decoder PRIVATE ${ENGINE_SRC_DIR})
    target_compile_definitions(test_video_decoder PRIVATE TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_link_libraries(test_video_decoder PRIVATE doctest_with_main spdlog::spdlog_header_only SDL3::SDL3
                          mfplat mfuuid ole32 oleaut32 windowscodecs)
    dbc_enable_warnings(test_video_decoder)
    doctest_discover_tests(test_video_decoder PROPERTIES LABELS "unit-video")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(test_engine_builtins PRIVATE PkgConfig::GSTREAMER)
    add_executable(test_video_decoder test_video_decoder.cpp
                   ${CMAKE_SOURCE_DIR}/src/engine/systems/video_decoder_gstreamer.cpp)
    target_include_directories(test_video_decoder PRIVATE ${ENGINE_SRC_DIR})
    target_compile_definitions(test_video_decoder PRIVATE TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_link_libraries(test_video_decoder PRIVATE doctest_with_main SDL3::SDL3
                          spdlog::spdlog_header_only PkgConfig::GSTREAMER)
    dbc_enable_warnings(test_video_decoder)
    doctest_discover_tests(test_video_decoder PROPERTIES LABELS "unit-video"
                          ENVIRONMENT "OPENDBC_HEADLESS=1")
    add_test(NAME video_decoder_without_plugins COMMAND test_video_decoder
             "--test-case=GStreamer reports missing playback plugins" --no-skip)
    set_tests_properties(video_decoder_without_plugins PROPERTIES LABELS "unit-video"
        ENVIRONMENT "OPENDBC_HEADLESS=1;GST_PLUGIN_SYSTEM_PATH_1_0=;GST_PLUGIN_PATH_1_0=;GST_REGISTRY_1_0=${CMAKE_CURRENT_BINARY_DIR}/video-empty-registry.bin")
endif()

add_executable(test_network test_network.cpp)
target_link_libraries(test_network PRIVATE doctest_with_main dbc_interpreter)
target_compile_definitions(test_network PRIVATE TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
doctest_discover_tests(test_network PROPERTIES LABELS "unit")

add_executable(test_enhancement_pack test_enhancement_pack.cpp)
target_link_libraries(test_enhancement_pack PRIVATE doctest_with_main dbc_interpreter)
target_compile_definitions(test_enhancement_pack PRIVATE TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
doctest_discover_tests(test_enhancement_pack PROPERTIES LABELS "unit" ENVIRONMENT "OPENDBC_HEADLESS=1")

# Plugins for the CALL DLL tests, named like a library of any platform so LOAD DLL "name.dll" finds them.
add_library(test_dll_plugin MODULE plugins/test_dll_plugin.c)
target_include_directories(test_dll_plugin PRIVATE ${PROJECT_SOURCE_DIR}/sdk)
add_library(test_not_plugin MODULE plugins/test_not_plugin.c)
set_target_properties(test_dll_plugin test_not_plugin PROPERTIES PREFIX "" DEBUG_POSTFIX "" C_VISIBILITY_PRESET hidden)
if(APPLE)
    set_target_properties(test_dll_plugin test_not_plugin PROPERTIES SUFFIX ".dylib")
endif()

add_executable(test_dll test_dll.cpp)
target_link_libraries(test_dll PRIVATE doctest_with_main dbc_interpreter)
target_compile_definitions(test_dll PRIVATE TEST_PLUGIN_DIR="$<TARGET_FILE_DIR:test_dll_plugin>")
add_dependencies(test_dll test_dll_plugin test_not_plugin)
doctest_discover_tests(test_dll PROPERTIES LABELS "unit")

add_executable(test_input_haptics test_input_haptics.cpp)
target_include_directories(test_input_haptics PRIVATE ${ENGINE_SRC_DIR})
target_link_libraries(test_input_haptics PRIVATE doctest_with_main dbc_engine)
doctest_discover_tests(test_input_haptics PROPERTIES LABELS "unit")

add_executable(test_command_line test_command_line.cpp)
target_link_libraries(test_command_line PRIVATE doctest_with_main dbc_interpreter)
doctest_discover_tests(test_command_line PROPERTIES LABELS "unit-cli")

add_executable(test_classic_cd_compat test_classic_cd_compat.cpp)
target_link_libraries(test_classic_cd_compat PRIVATE doctest_with_main dbc_interpreter)
doctest_discover_tests(test_classic_cd_compat PROPERTIES LABELS "unit")

add_executable(test_program_image test_program_image.cpp)
target_link_libraries(test_program_image PRIVATE doctest_with_main dbc_interpreter)
doctest_discover_tests(test_program_image PROPERTIES LABELS "unit-cli")

add_executable(test_project_resolver test_project_resolver.cpp)
target_link_libraries(test_project_resolver PRIVATE doctest_with_main dbc_interpreter)
doctest_discover_tests(test_project_resolver PROPERTIES LABELS "unit-cli;unit-language")

# --- Test: debug system ---
add_executable(test_debug_system test_debug_system.cpp)
target_include_directories(test_debug_system PRIVATE ${ENGINE_SRC_DIR})
target_link_libraries(test_debug_system PRIVATE doctest_with_main dbc_engine)
doctest_discover_tests(test_debug_system PROPERTIES LABELS "unit")

if(TARGET nlohmann_json::nlohmann_json AND NOT ANDROID AND NOT IOS)
    if(SDLSHADERCROSS_DXC)
        add_executable(test_dxc_optimizer test_dxc_optimizer.cpp)
        target_include_directories(test_dxc_optimizer SYSTEM PRIVATE
            ${sdl3_shadercross_SOURCE_DIR}/external/DirectXShaderCompiler/include)
        target_compile_definitions(test_dxc_optimizer PRIVATE DXC_API_IMPORT=)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            # DXC's public COM declarations use Clang's UUID extensions.
            target_compile_options(test_dxc_optimizer PRIVATE -fms-extensions)
        endif()
        target_link_libraries(test_dxc_optimizer PRIVATE
            doctest_with_main SDL3_shadercross::SDL3_shadercross)
        doctest_discover_tests(test_dxc_optimizer PROPERTIES LABELS "unit-studio-shaders")
    endif()

    add_executable(test_shader_compiler
        test_shader_compiler.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/shader_compiler.cpp
    )
    target_include_directories(test_shader_compiler PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src)
    target_link_libraries(test_shader_compiler PRIVATE
        doctest_with_main
        dbc_interpreter
        SDL3::SDL3
        SDL3_shadercross::SDL3_shadercross
        spirv-cross-core
        nlohmann_json::nlohmann_json
    )
    doctest_discover_tests(test_shader_compiler PROPERTIES LABELS "unit-studio-shaders")

    add_executable(test_project_settings
        test_project_settings.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/settings.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/paths.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/i18n.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/project_settings.cpp
    )
    target_include_directories(test_project_settings PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src)
    target_link_libraries(test_project_settings PRIVATE
        doctest_with_main
        dbc_interpreter
        nlohmann_json::nlohmann_json
    )
    doctest_discover_tests(test_project_settings PROPERTIES LABELS "unit-studio")

    add_executable(test_studio_reference
        test_studio_reference_archive.cpp
        test_studio_reference_panel.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/reference_archive.cpp
    )
    add_dependencies(test_studio_reference opendbc_studio_reference)
    target_include_directories(test_studio_reference PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/tools/studio/src
    )
    target_compile_definitions(test_studio_reference PRIVATE
        OPENDBC_REFERENCE_ARCHIVE_PATH="${CMAKE_BINARY_DIR}/tools/studio/generated/reference.dbcref")
    target_link_libraries(test_studio_reference PRIVATE doctest_with_main imhtml opendbc_miniz)
    doctest_discover_tests(test_studio_reference PROPERTIES LABELS "unit-studio")

    add_executable(test_studio_new_project
        test_studio_new_project.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/new_project.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/i18n.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/project_settings.cpp
    )
    target_include_directories(test_studio_new_project PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src)
    target_link_libraries(test_studio_new_project PRIVATE
        doctest_with_main
        dbc_interpreter
        nlohmann_json::nlohmann_json
    )
    doctest_discover_tests(test_studio_new_project PROPERTIES LABELS "unit-studio")

    add_executable(test_studio_asset_library
        test_studio_asset_library.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/asset_library.cpp
    )
    target_include_directories(test_studio_asset_library PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src)
    target_link_libraries(test_studio_asset_library PRIVATE doctest_with_main dbc_interpreter)
    doctest_discover_tests(test_studio_asset_library PROPERTIES LABELS "unit-studio")

    add_executable(test_studio_touch_gesture
        test_studio_touch_gesture.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/touch_gesture.cpp
    )
    target_include_directories(test_studio_touch_gesture PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src)
    target_link_libraries(test_studio_touch_gesture PRIVATE doctest_with_main)
    doctest_discover_tests(test_studio_touch_gesture PROPERTIES LABELS "unit-studio")

    add_executable(test_studio_snippets
        test_studio_snippets.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/i18n.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/builtin_snippets.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/snippet_library.cpp
    )
    add_dependencies(test_studio_snippets opendbc_studio_snippets)
    target_include_directories(test_studio_snippets PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src
                               ${CMAKE_BINARY_DIR}/tools/studio/generated)
    target_compile_definitions(test_studio_snippets PRIVATE TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_link_libraries(test_studio_snippets PRIVATE doctest_with_main dbc_interpreter)
    doctest_discover_tests(test_studio_snippets PROPERTIES LABELS "unit-studio")

    add_executable(test_artifact_export
        test_artifact_export.cpp
        test_export_readiness.cpp
        test_process_runner.cpp
        test_studio_execution.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/android_keystore.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/artifact_export_service.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/export_android.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/export_common.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/export_desktop.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/export_ios.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/export_job.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/export_readiness.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/execution_adapter.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/process_runner.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/toolchain_locator.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/toolchain/windows_resources.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/settings.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/paths.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/i18n.cpp
        ${CMAKE_SOURCE_DIR}/tools/studio/src/core/project_settings.cpp
    )
    target_include_directories(test_artifact_export PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/src)
    target_link_libraries(test_artifact_export PRIVATE
        doctest_with_main
        dbc_interpreter
        nlohmann_json::nlohmann_json
    )
    target_compile_definitions(test_artifact_export PRIVATE
        OPENDBC_TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        OPENDBC_TEST_RUNNER="$<TARGET_FILE:opendbc-runner>")
    add_dependencies(test_artifact_export opendbc-runner)
    if(WIN32)
        target_sources(test_artifact_export PRIVATE test_windows_export.cpp)
        target_compile_definitions(test_artifact_export PRIVATE
            OPENDBC_TEST_STUDIO="$<TARGET_FILE:opendbc>"
            OPENDBC_TEST_VERSION="${OPENDBC_VERSION}")
        target_link_libraries(test_artifact_export PRIVATE version)
        add_dependencies(test_artifact_export opendbc)
    endif()
    doctest_discover_tests(test_artifact_export PROPERTIES LABELS "unit-studio-packaging")
endif()

# The tests are OpenDBC code too.
foreach(test_target IN ITEMS test_language_profile test_language_catalogue test_frontend test_vm test_studio_language
        test_studio_run_plan test_apple_sandbox test_sandbox_guards test_studio_editor test_studio_scene test_studio_scene_render test_studio_scene_view
        test_studio_media
        test_engine_math test_collision_math test_bsp_world test_terrain_mesh test_triangle_order test_engine_builtins test_network test_dll test_input_haptics test_command_line test_classic_cd_compat
        test_program_image test_project_resolver test_debug_system
        test_shader_compiler test_project_settings test_studio_reference test_studio_new_project test_studio_snippets
        test_studio_touch_gesture test_studio_asset_library
        test_artifact_export)
    if(TARGET ${test_target})
        dbc_enable_warnings(${test_target})
    endif()
endforeach()

if(TARGET OpenXR::headers)
    add_executable(test_vr test_vr.cpp)
    target_link_libraries(test_vr PRIVATE doctest_with_main dbc_interpreter OpenXR::headers)
    target_compile_definitions(test_vr PRIVATE OPENDBC_OPENXR=1)
    dbc_enable_warnings(test_vr)
    doctest_discover_tests(test_vr PROPERTIES LABELS "unit-vr")

    add_executable(test_vr_advanced test_vr_advanced.cpp)
    target_link_libraries(test_vr_advanced PRIVATE doctest_with_main dbc_interpreter OpenXR::headers)
    target_compile_definitions(test_vr_advanced PRIVATE OPENDBC_OPENXR=1)
    dbc_enable_warnings(test_vr_advanced)
    doctest_discover_tests(test_vr_advanced PROPERTIES LABELS "unit-vr")
endif()
