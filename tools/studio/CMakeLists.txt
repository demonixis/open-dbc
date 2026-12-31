cmake_minimum_required(VERSION 3.24)
project(OpenDBCStudio LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)

# --- Dear ImGui (docking branch) -------------------------------------------
# No CMakeLists upstream: FetchContent only populates, the target is built here.
opendbc_fetch_dependency(imgui
    https://github.com/ocornut/imgui.git
    9b4eb24cee2071e61dc1f9ef3e5228097cdde720
    PATCH_COMMAND ${CMAKE_COMMAND}
                  -DOPENDBC_GIT_EXECUTABLE=${GIT_EXECUTABLE}
                  -DOPENDBC_PATCH_SOURCE_DIR=<SOURCE_DIR>
                  -DOPENDBC_PATCH_FILE=${CMAKE_SOURCE_DIR}/cmake/patches/imgui-sdlgpu-ios-msl.patch
                  -P ${CMAKE_SOURCE_DIR}/cmake/apply_idempotent_patch.cmake
)
FetchContent_MakeAvailable(imgui)

add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlgpu3.cpp
    ${imgui_SOURCE_DIR}/misc/freetype/imgui_freetype.cpp
)

target_include_directories(imgui SYSTEM PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
)

# FreeType, already built for SDL3_ttf, renders small text more sharply than stb_truetype at 100% scale.
target_compile_definitions(imgui PUBLIC IMGUI_ENABLE_FREETYPE)
if(OPENDBC_SANDBOXED)
    target_compile_definitions(imgui PRIVATE IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS)
endif()
target_link_libraries(imgui PUBLIC SDL3::SDL3 PRIVATE freetype)

# --- Offline HTML reference ------------------------------------------------
opendbc_begin_dependencies()
opendbc_fetch_dependency(litehtml
    https://github.com/litehtml/litehtml.git
    8836bc1bc35ca0cfd71dc0386ef841d5cbc3bd5e # Required by ImHTML v0.4.0
    SOURCE_SUBDIR opendbc-sources-only
    PATCH_COMMAND ${CMAKE_COMMAND}
                  -DOPENDBC_GIT_EXECUTABLE=${GIT_EXECUTABLE}
                  -DOPENDBC_PATCH_SOURCE_DIR=<SOURCE_DIR>
                  -DOPENDBC_PATCH_FILE=${CMAKE_SOURCE_DIR}/cmake/patches/litehtml-reference-viewport.patch
                  -P ${CMAKE_SOURCE_DIR}/cmake/apply_idempotent_patch.cmake
)
FetchContent_MakeAvailable(litehtml)
set(LITEHTML_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(EXTERNAL_GUMBO OFF CACHE BOOL "" FORCE)
add_subdirectory("${litehtml_SOURCE_DIR}" "${litehtml_BINARY_DIR}" EXCLUDE_FROM_ALL)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND TARGET litehtml)
    target_compile_options(litehtml PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-include;cstdlib>)
endif()

opendbc_fetch_dependency(imhtml
    https://github.com/BigJk/ImHTML.git
    5ef184de785e763d250f93ada84145e301bae301 # v0.4.0
    SOURCE_SUBDIR opendbc-sources-only
    PATCH_COMMAND ${CMAKE_COMMAND}
                  -DOPENDBC_GIT_EXECUTABLE=${GIT_EXECUTABLE}
                  -DOPENDBC_PATCH_SOURCE_DIR=<SOURCE_DIR>
                  -DOPENDBC_PATCH_FILE=${CMAKE_SOURCE_DIR}/cmake/patches/imhtml-reference-viewer.patch
                  -P ${CMAKE_SOURCE_DIR}/cmake/apply_idempotent_patch.cmake
)
FetchContent_MakeAvailable(imhtml)
add_library(imhtml STATIC "${imhtml_SOURCE_DIR}/imhtml.cpp")
target_include_directories(imhtml SYSTEM PUBLIC "${imhtml_SOURCE_DIR}")
target_link_libraries(imhtml PUBLIC imgui PRIVATE litehtml)
set_target_properties(imhtml litehtml gumbo PROPERTIES POSITION_INDEPENDENT_CODE ON)
opendbc_end_dependencies()

# --- ImGuiColorTextEdit (goossens fork) ------------------------------------
# Syntax-highlighting code editor widget: markers, squigglies, autocomplete,
# hover callbacks and a built-in find/replace window.
opendbc_fetch_dependency(imgui_texteditor
    https://github.com/goossens/ImGuiColorTextEdit.git
    cfc3f68ab307d695c66fde5fc90f16a8f14ca6cb
    PATCH_COMMAND ${CMAKE_COMMAND}
                  -DOPENDBC_GIT_EXECUTABLE=${GIT_EXECUTABLE}
                  -DOPENDBC_PATCH_SOURCE_DIR=<SOURCE_DIR>
                  -DOPENDBC_PATCH_FILE=${CMAKE_SOURCE_DIR}/cmake/patches/texteditor-follow-cursor.patch
                  -P ${CMAKE_SOURCE_DIR}/cmake/apply_idempotent_patch.cmake
          COMMAND ${CMAKE_COMMAND}
                  -DOPENDBC_GIT_EXECUTABLE=${GIT_EXECUTABLE}
                  -DOPENDBC_PATCH_SOURCE_DIR=<SOURCE_DIR>
                  -DOPENDBC_PATCH_FILE=${CMAKE_SOURCE_DIR}/cmake/patches/texteditor-type-over-closers.patch
                  -P ${CMAKE_SOURCE_DIR}/cmake/apply_idempotent_patch.cmake
          COMMAND ${CMAKE_COMMAND}
                  -DOPENDBC_GIT_EXECUTABLE=${GIT_EXECUTABLE}
                  -DOPENDBC_PATCH_SOURCE_DIR=<SOURCE_DIR>
                  -DOPENDBC_PATCH_FILE=${CMAKE_SOURCE_DIR}/cmake/patches/texteditor-touch-caret.patch
                  -P ${CMAKE_SOURCE_DIR}/cmake/apply_idempotent_patch.cmake
)
FetchContent_MakeAvailable(imgui_texteditor)

add_library(imgui_texteditor STATIC
    ${imgui_texteditor_SOURCE_DIR}/TextEditor.cpp
    ${imgui_texteditor_SOURCE_DIR}/extras/TrieAutoComplete.cpp
)

target_include_directories(imgui_texteditor SYSTEM PUBLIC
    ${imgui_texteditor_SOURCE_DIR}
    ${imgui_texteditor_SOURCE_DIR}/extras
)

target_link_libraries(imgui_texteditor PUBLIC imgui)

# --- ImGuizmo --------------------------------------------------------------
# Translate, rotate and scale gizmos for the Scene view. Its own CMakeLists builds
# a copy of Dear ImGui, so only the sources are fetched (SOURCE_SUBDIR has none).
opendbc_fetch_dependency(imguizmo
    https://github.com/CedricGuillemet/ImGuizmo.git
    105e4fde45e4e74aae8973d98750820ef7aca7e2
    SOURCE_SUBDIR opendbc-sources-only
)
FetchContent_MakeAvailable(imguizmo)

add_library(imguizmo STATIC ${imguizmo_SOURCE_DIR}/src/ImGuizmo.cpp)
target_include_directories(imguizmo SYSTEM PUBLIC ${imguizmo_SOURCE_DIR}/src)
target_link_libraries(imguizmo PUBLIC imgui)

# --- nlohmann/json ---------------------------------------------------------
set(JSON_BuildTests OFF CACHE INTERNAL "")
set(JSON_Install OFF CACHE INTERNAL "")
opendbc_fetch_dependency(nlohmann_json
    https://github.com/nlohmann/json.git
    9cca280a4d0ccf0c08f47a99aa71d1b0e52f8d03
)
FetchContent_MakeAvailable(nlohmann_json)

set(OPENDBC_GENERATED_LICENSE_DIR "${CMAKE_BINARY_DIR}/licenses/third-party")
file(MAKE_DIRECTORY "${OPENDBC_GENERATED_LICENSE_DIR}")
set(OPENDBC_THIRD_PARTY_LICENSES
    "${sdl3_SOURCE_DIR}/LICENSE.txt|SDL3.txt"
    "${sdl3_image_SOURCE_DIR}/LICENSE.txt|SDL3_image.txt"
    "${sdl3_mixer_SOURCE_DIR}/LICENSE.txt|SDL3_mixer.txt"
    "${sdl3_mixer_SOURCE_DIR}/src/dr_libs/LICENSE|dr_mp3.txt"
    "${tinysoundfont_SOURCE_DIR}/LICENSE|TinySoundFont.txt"
    "${sdl3_ttf_SOURCE_DIR}/LICENSE.txt|SDL3_ttf.txt"
    "${sdl3_ttf_SOURCE_DIR}/external/freetype/docs/FTL.TXT|FreeType.txt"
    "${assimp_SOURCE_DIR}/LICENSE|Assimp.txt"
    "${assimp_SOURCE_DIR}/contrib/openddlparser/LICENSE|openddlparser.txt"
    "${assimp_SOURCE_DIR}/contrib/rapidjson/license.txt|RapidJSON.txt"
    "${glm_SOURCE_DIR}/copying.txt|GLM.txt"
    "${spdlog_SOURCE_DIR}/LICENSE|spdlog.txt"
    "${imgui_SOURCE_DIR}/LICENSE.txt|Dear_ImGui.txt"
    "${imhtml_SOURCE_DIR}/LICENSE|ImHTML.txt"
    "${litehtml_SOURCE_DIR}/LICENSE|litehtml.txt"
    "${litehtml_SOURCE_DIR}/src/gumbo/LICENSE|Gumbo.txt"
    "${imgui_texteditor_SOURCE_DIR}/LICENSE|ImGuiColorTextEdit.txt"
    "${imguizmo_SOURCE_DIR}/LICENSE|ImGuizmo.txt"
    "${nlohmann_json_SOURCE_DIR}/LICENSE.MIT|nlohmann_json.txt"
    "${unordered_dense_SOURCE_DIR}/LICENSE|unordered_dense.txt"
    "${enet_SOURCE_DIR}/LICENSE|ENet.txt"
    "${miniz_SOURCE_DIR}/LICENSE|miniz.txt"
    "${ogg_SOURCE_DIR}/COPYING|libogg.txt"
    "${vorbis_SOURCE_DIR}/COPYING|libvorbis.txt"
    "${joltphysics_SOURCE_DIR}/LICENSE|JoltPhysics.txt")
if(TARGET OpenXR::headers)
    list(APPEND OPENDBC_THIRD_PARTY_LICENSES
        "${OPENDBC_OPENXR_SOURCE_DIR}/LICENSE|OpenXR-SDK.txt"
        "${OPENDBC_OPENXR_SOURCE_DIR}/src/external/jsoncpp/LICENSE|jsoncpp.txt")
endif()
if(TARGET SDL3_shadercross::SDL3_shadercross)
    list(APPEND OPENDBC_THIRD_PARTY_LICENSES
        "${sdl3_shadercross_SOURCE_DIR}/LICENSE.txt|SDL3_shadercross.txt"
        "${sdl3_shadercross_SOURCE_DIR}/external/SPIRV-Cross/LICENSE|SPIRV-Cross.txt"
        "${sdl3_shadercross_SOURCE_DIR}/external/SPIRV-Tools/LICENSE|SPIRV-Tools.txt"
        "${sdl3_shadercross_SOURCE_DIR}/external/SPIRV-Headers/LICENSE|SPIRV-Headers.txt")
    if(SDLSHADERCROSS_DXC)
        list(APPEND OPENDBC_THIRD_PARTY_LICENSES
            "${sdl3_shadercross_SOURCE_DIR}/external/DirectXShaderCompiler/LICENSE.TXT|DirectXShaderCompiler.txt")
    endif()
endif()
set(OPENDBC_GENERATED_LICENSES)
foreach(OPENDBC_LICENSE_ENTRY IN LISTS OPENDBC_THIRD_PARTY_LICENSES)
    string(REPLACE "|" ";" OPENDBC_LICENSE_PARTS "${OPENDBC_LICENSE_ENTRY}")
    list(GET OPENDBC_LICENSE_PARTS 0 OPENDBC_LICENSE_SOURCE)
    list(GET OPENDBC_LICENSE_PARTS 1 OPENDBC_LICENSE_NAME)
    if(NOT EXISTS "${OPENDBC_LICENSE_SOURCE}")
        message(FATAL_ERROR "Pinned dependency license is missing: ${OPENDBC_LICENSE_SOURCE}")
    endif()
    configure_file("${OPENDBC_LICENSE_SOURCE}"
        "${OPENDBC_GENERATED_LICENSE_DIR}/${OPENDBC_LICENSE_NAME}" COPYONLY)
    list(APPEND OPENDBC_GENERATED_LICENSES
        "${OPENDBC_GENERATED_LICENSE_DIR}/${OPENDBC_LICENSE_NAME}")
endforeach()

# --- OpenDBC ---------------------------------------------------------------
set(STUDIO_SOURCES
    src/main.cpp
    src/app.cpp
    src/app.hpp
    src/theme.cpp
    src/theme.hpp

    src/toolchain/execution_adapter.cpp
    src/toolchain/execution_adapter.hpp
    src/toolchain/active_run_planner.cpp
    src/toolchain/active_run_planner.hpp
    src/toolchain/android_keystore.cpp
    src/toolchain/android_keystore.hpp
    src/toolchain/artifact_export_service.cpp
    src/toolchain/artifact_export_service.hpp
    src/toolchain/export_android.cpp
    src/toolchain/export_common.cpp
    src/toolchain/export_desktop.cpp
    src/toolchain/export_internal.hpp
    src/toolchain/export_job.cpp
    src/toolchain/export_job.hpp
    src/toolchain/export_readiness.cpp
    src/toolchain/export_readiness.hpp
    src/toolchain/export_ios.cpp
    src/toolchain/process_runner.cpp
    src/toolchain/process_runner.hpp
    src/toolchain/toolchain_locator.cpp
    src/toolchain/toolchain_locator.hpp
    src/toolchain/windows_resources.cpp
    src/toolchain/windows_resources.hpp
    src/toolchain/icon_generator.cpp
    src/toolchain/icon_generator.hpp

    src/core/asset_library.cpp
    src/core/asset_library.hpp
    src/core/bundled_resources.cpp
    src/core/bundled_resources.hpp
    src/core/builtin_snippets.cpp
    src/core/file_dialog.cpp
    src/core/file_dialog.hpp
    src/core/gpu_texture.cpp
    src/core/gpu_texture.hpp
    src/core/i18n.cpp
    src/core/i18n.hpp
    src/core/launch_args.hpp
    src/core/locales.cpp
    src/core/locales.hpp
    src/core/macos_app_menu.hpp
    src/core/media_catalogue.cpp
    src/core/media_catalogue.hpp
    src/core/new_project.cpp
    src/core/new_project.hpp
    src/core/paths.cpp
    src/core/paths.hpp
    src/core/safe_area.hpp
    src/core/screen_keyboard.hpp
    src/core/security_bookmarks.hpp
    src/core/stop_button.hpp
    src/core/touch_gesture.cpp
    src/core/touch_gesture.hpp
    src/core/project_settings.cpp
    src/core/project_settings.hpp
    src/core/recovery.cpp
    src/core/recovery.hpp
    src/core/reference_archive.cpp
    src/core/reference_archive.hpp
    src/core/platform.hpp
    src/core/settings.cpp
    src/core/settings.hpp
    src/core/snippet_library.cpp
    src/core/snippet_library.hpp
    src/core/text_encoding.cpp
    src/core/text_encoding.hpp
    src/core/workspace.cpp
    src/core/workspace.hpp

    src/dba/code_outline.cpp
    src/dba/code_outline.hpp
    src/dba/command_database.cpp
    src/dba/command_database.hpp
    src/dba/completion.cpp
    src/dba/completion.hpp
    src/dba/language.cpp
    src/dba/language.hpp
    src/dba/reference.cpp
    src/dba/source_symbols.cpp
    src/dba/source_symbols.hpp
    src/dba/reference.hpp

    src/panels/asset_library_window.cpp
    src/panels/asset_library_window.hpp
    src/panels/asset_preview.cpp
    src/panels/build_window.cpp
    src/panels/build_window.hpp
    src/panels/asset_preview.hpp
    src/panels/code_panel.cpp
    src/panels/code_panel.hpp
    src/panels/completion_popup.cpp
    src/panels/completion_popup.hpp
    src/panels/editor_panel.cpp
    src/panels/editor_panel.hpp
    src/panels/media_panel.cpp
    src/panels/media_panel.hpp
    src/panels/output_panel.cpp
    src/panels/output_panel.hpp
    src/panels/problems_panel.cpp
    src/panels/problems_panel.hpp
    src/panels/project_panel.cpp
    src/panels/project_panel.hpp
    src/panels/project_settings_window.cpp
    src/panels/project_settings_window.hpp
    src/panels/reference_panel.cpp
    src/panels/reference_panel.hpp
    src/panels/scene_assets.cpp
    src/panels/scene_editor.cpp
    src/panels/scene_editor.hpp
    src/panels/scene_inspector.cpp
    src/panels/scene_paint.cpp
    src/panels/scene_sculpt.cpp
    src/panels/scene_viewport.cpp
    src/panels/snippet_window.cpp
    src/panels/snippet_window.hpp

    src/scene/heightmap.cpp
    src/scene/heightmap.hpp
    src/scene/scene_capture.cpp
    src/scene/scene_capture.hpp
    src/scene/scene_patch.cpp
    src/scene/scene_patch.hpp
    src/scene/scene_codegen.cpp
    src/scene/scene_codegen.hpp
    src/scene/scene_document.cpp
    src/scene/scene_document.hpp
    src/scene/scene_geometry.cpp
    src/scene/scene_geometry.hpp
    src/scene/scene_integration.cpp
    src/scene/scene_integration.hpp
    src/scene/scene_renderer.cpp
    src/scene/scene_renderer.hpp
)

if(NOT ANDROID AND NOT IOS AND NOT OPENDBC_MACOS_MAS)
    list(APPEND STUDIO_SOURCES
        src/toolchain/shader_compiler.cpp
        src/toolchain/shader_compiler.hpp)
endif()

if(APPLE AND NOT IOS)
    list(APPEND STUDIO_SOURCES src/core/macos_app_menu.mm)
    set_source_files_properties(src/core/macos_app_menu.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
endif()

if(OPENDBC_MACOS_MAS)
    list(APPEND STUDIO_SOURCES src/core/security_bookmarks_macos.mm)
    set_source_files_properties(src/core/security_bookmarks_macos.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
endif()

if(APPLE AND NOT IOS AND NOT OPENDBC_MACOS_MAS)
    set(STUDIO_ICON "${CMAKE_CURRENT_LIST_DIR}/../../resources/editor.icns")
    set_source_files_properties("${STUDIO_ICON}" PROPERTIES
        MACOSX_PACKAGE_LOCATION Resources
    )
    list(APPEND STUDIO_SOURCES "${STUDIO_ICON}")
elseif(WIN32)
    set(OPENDBC_STUDIO_ICON "${CMAKE_SOURCE_DIR}/resources/editor.ico")
    configure_file("${CMAKE_SOURCE_DIR}/resources/editor.rc.in" "${CMAKE_CURRENT_BINARY_DIR}/editor.rc" @ONLY)
    list(APPEND STUDIO_SOURCES "${CMAKE_CURRENT_BINARY_DIR}/editor.rc")
endif()

if(ANDROID)
    add_library(opendbc SHARED ${STUDIO_SOURCES})
    set_target_properties(opendbc PROPERTIES OUTPUT_NAME main)
    target_link_options(opendbc PRIVATE $<$<CONFIG:Release>:-Wl,--strip-all>)
else()
    add_executable(opendbc MACOSX_BUNDLE ${STUDIO_SOURCES})
endif()

if(COMMAND opendbc_deploy_resources)
    opendbc_deploy_resources(opendbc)
endif()

# The textures of Assets > Texture Library, beside the Studio's other resources. Xcode copies the
# folder itself on iOS and macOS MAS, where a post-build step cannot populate an archive bundle.
set(STUDIO_ASSET_LIBRARY "${CMAKE_SOURCE_DIR}/resources/asset_library")
if(IOS OR OPENDBC_MACOS_MAS)
    set_source_files_properties("${STUDIO_ASSET_LIBRARY}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(opendbc PRIVATE "${STUDIO_ASSET_LIBRARY}")
elseif(NOT ANDROID)
    if(APPLE)
        set(STUDIO_RESOURCE_DIR "$<TARGET_BUNDLE_DIR:opendbc>/Contents/Resources")
    else()
        set(STUDIO_RESOURCE_DIR "$<TARGET_FILE_DIR:opendbc>")
    endif()
    add_custom_command(TARGET opendbc POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${STUDIO_ASSET_LIBRARY}" "${STUDIO_RESOURCE_DIR}/asset_library"
        COMMENT "Deploy the texture library for opendbc"
        VERBATIM)
endif()

if(IOS OR ANDROID OR OPENDBC_MACOS_MAS)
    # The demos written for OpenDBC ship as the Samples location. They are staged at configure time,
    # without the logs of local runs, and the app's package takes the folder. A Classic demo has no
    # project file to name its dialect, so it gets the settings file the Studio would have written.
    set(STUDIO_SAMPLE_STAGE "${CMAKE_CURRENT_BINARY_DIR}/samples")
    file(REMOVE_RECURSE "${STUDIO_SAMPLE_STAGE}")
    foreach(STUDIO_SAMPLE_FAMILY IN ITEMS dbpro dbc)
        file(GLOB STUDIO_SAMPLES LIST_DIRECTORIES true "${CMAKE_SOURCE_DIR}/examples/${STUDIO_SAMPLE_FAMILY}/demos/*")
        foreach(STUDIO_SAMPLE IN LISTS STUDIO_SAMPLES)
            if(NOT IS_DIRECTORY "${STUDIO_SAMPLE}")
                continue()
            endif()
            get_filename_component(STUDIO_SAMPLE_NAME "${STUDIO_SAMPLE}" NAME)
            file(COPY "${STUDIO_SAMPLE}" DESTINATION "${STUDIO_SAMPLE_STAGE}" PATTERN "*.log" EXCLUDE)
            if(STUDIO_SAMPLE_FAMILY STREQUAL "dbc")
                file(WRITE "${STUDIO_SAMPLE_STAGE}/${STUDIO_SAMPLE_NAME}/.opendbc-project.json"
                    "{\"language\": {\"dialect\": \"dbc\"}}\n")
            endif()
        endforeach()
    endforeach()
endif()

if(ANDROID)
    target_compile_definitions(opendbc PRIVATE DBC_STUDIO_SANDBOXED=1 DBC_STUDIO_ANDROID=1)
    target_sources(opendbc PRIVATE src/core/android_bridge.cpp)
elseif(IOS)
    target_compile_definitions(opendbc PRIVATE DBC_STUDIO_SANDBOXED=1 DBC_STUDIO_IOS=1)
    target_sources(opendbc PRIVATE src/core/screen_keyboard_ios.mm src/core/stop_button_ios.mm)
    set_source_files_properties(src/core/screen_keyboard_ios.mm src/core/stop_button_ios.mm
        PROPERTIES COMPILE_OPTIONS -fobjc-arc)
elseif(OPENDBC_MACOS_MAS)
    target_compile_definitions(opendbc PRIVATE DBC_STUDIO_SANDBOXED=1)
endif()

target_include_directories(opendbc PRIVATE src)

# The Scene view's shaders are compiled like the engine's (tools/shaderc) and embedded.
set(STUDIO_SHADER_DIR "${CMAKE_CURRENT_LIST_DIR}/shaders")
set(STUDIO_SHADER_STEMS scene_mesh scene_line)
set(STUDIO_SHADER_INPUTS)
foreach(STUDIO_SHADER_STEM IN LISTS STUDIO_SHADER_STEMS)
    foreach(STUDIO_SHADER_FILE IN ITEMS vert.spv frag.spv vert.msl frag.msl)
        list(APPEND STUDIO_SHADER_INPUTS "${STUDIO_SHADER_DIR}/${STUDIO_SHADER_STEM}.${STUDIO_SHADER_FILE}")
    endforeach()
endforeach()
set(STUDIO_SHADER_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/generated/scene_shaders.inc")
add_custom_command(
    OUTPUT "${STUDIO_SHADER_INCLUDE}"
    COMMAND ${CMAKE_COMMAND} -DOUTPUT=${STUDIO_SHADER_INCLUDE} -DSOURCE_DIR=${STUDIO_SHADER_DIR}
            "-DSTEMS=${STUDIO_SHADER_STEMS}" -P "${CMAKE_CURRENT_LIST_DIR}/cmake/embed_shaders.cmake"
    DEPENDS ${STUDIO_SHADER_INPUTS} "${CMAKE_CURRENT_LIST_DIR}/cmake/embed_shaders.cmake"
    COMMENT "Embed the Studio Scene view shaders"
    VERBATIM)
# A target of its own, so the Scene renderer test can depend on the include too.
add_custom_target(opendbc_scene_shaders DEPENDS "${STUDIO_SHADER_INCLUDE}")
add_dependencies(opendbc opendbc_scene_shaders)
target_include_directories(opendbc PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")

# Keep the site generator's category pages compressed as a single Studio resource.
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
file(GLOB_RECURSE STUDIO_REFERENCE_EXAMPLES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/examples/*.dba")
set(STUDIO_REFERENCE_ARCHIVE "${CMAKE_CURRENT_BINARY_DIR}/generated/reference.dbcref")
set(STUDIO_REFERENCE_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/generated/studio_reference.inc")
add_custom_command(
    OUTPUT "${STUDIO_REFERENCE_ARCHIVE}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/scripts/generate_api_docs.py"
        --archive "${STUDIO_REFERENCE_ARCHIVE}"
    DEPENDS "${CMAKE_SOURCE_DIR}/scripts/generate_api_docs.py"
            "${CMAKE_SOURCE_DIR}/scripts/generate_language_references.py"
            "${CMAKE_SOURCE_DIR}/scripts/audit_language_catalogue.py"
            "${CMAKE_SOURCE_DIR}/scripts/data/dbc_catalogue_evidence.tsv"
            "${CMAKE_SOURCE_DIR}/scripts/data/language_catalogue_editorial.json"
            "${CMAKE_SOURCE_DIR}/src/language/language_catalogue.cpp"
            "${CMAKE_SOURCE_DIR}/src/language/language_catalogue.inc"
            "${CMAKE_SOURCE_DIR}/src/language/dbpro_compatibility_stubs.inc"
            ${STUDIO_REFERENCE_EXAMPLES}
    COMMENT "Generate the compressed OpenDBC HTML reference"
    VERBATIM)
add_custom_command(
    OUTPUT "${STUDIO_REFERENCE_INCLUDE}"
    COMMAND ${CMAKE_COMMAND} -DOUTPUT=${STUDIO_REFERENCE_INCLUDE}
            -DSOURCE_DIR=${CMAKE_CURRENT_BINARY_DIR}/generated -DFILES=reference.dbcref
            -DARRAY=KStudioReferenceFiles -P "${CMAKE_SOURCE_DIR}/cmake/embed_files.cmake"
    DEPENDS "${STUDIO_REFERENCE_ARCHIVE}" "${CMAKE_SOURCE_DIR}/cmake/embed_files.cmake"
    COMMENT "Embed the offline Studio reference"
    VERBATIM)
add_custom_target(opendbc_studio_reference DEPENDS "${STUDIO_REFERENCE_INCLUDE}")
add_dependencies(opendbc opendbc_studio_reference)

# Built-in snippets are .dba files embedded the same way.
set(STUDIO_SNIPPET_DIR "${CMAKE_CURRENT_LIST_DIR}/snippets")
file(GLOB STUDIO_SNIPPET_INPUTS CONFIGURE_DEPENDS "${STUDIO_SNIPPET_DIR}/*.dba")
set(STUDIO_SNIPPET_FILES)
foreach(STUDIO_SNIPPET_INPUT IN LISTS STUDIO_SNIPPET_INPUTS)
    get_filename_component(STUDIO_SNIPPET_NAME "${STUDIO_SNIPPET_INPUT}" NAME)
    list(APPEND STUDIO_SNIPPET_FILES "${STUDIO_SNIPPET_NAME}")
endforeach()
set(STUDIO_SNIPPET_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/generated/studio_snippets.inc")
add_custom_command(
    OUTPUT "${STUDIO_SNIPPET_INCLUDE}"
    COMMAND ${CMAKE_COMMAND} -DOUTPUT=${STUDIO_SNIPPET_INCLUDE} -DSOURCE_DIR=${STUDIO_SNIPPET_DIR}
            "-DFILES=${STUDIO_SNIPPET_FILES}" -DARRAY=KBuiltinSnippetFiles
            -P "${CMAKE_SOURCE_DIR}/cmake/embed_files.cmake"
    DEPENDS ${STUDIO_SNIPPET_INPUTS} "${CMAKE_SOURCE_DIR}/cmake/embed_files.cmake"
    COMMENT "Embed the Studio snippets"
    VERBATIM)
add_custom_target(opendbc_studio_snippets DEPENDS "${STUDIO_SNIPPET_INCLUDE}")
add_dependencies(opendbc opendbc_studio_snippets)

# Interface translations too: a new language only takes a new file in this folder.
set(STUDIO_LOCALE_DIR "${CMAKE_CURRENT_LIST_DIR}/locales")
file(GLOB STUDIO_LOCALE_INPUTS CONFIGURE_DEPENDS "${STUDIO_LOCALE_DIR}/*.json")
set(STUDIO_LOCALE_FILES)
foreach(STUDIO_LOCALE_INPUT IN LISTS STUDIO_LOCALE_INPUTS)
    get_filename_component(STUDIO_LOCALE_NAME "${STUDIO_LOCALE_INPUT}" NAME)
    list(APPEND STUDIO_LOCALE_FILES "${STUDIO_LOCALE_NAME}")
endforeach()
set(STUDIO_LOCALE_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/generated/studio_locales.inc")
add_custom_command(
    OUTPUT "${STUDIO_LOCALE_INCLUDE}"
    COMMAND ${CMAKE_COMMAND} -DOUTPUT=${STUDIO_LOCALE_INCLUDE} -DSOURCE_DIR=${STUDIO_LOCALE_DIR}
            "-DFILES=${STUDIO_LOCALE_FILES}" -DARRAY=KTranslationCatalogueFiles
            -P "${CMAKE_SOURCE_DIR}/cmake/embed_files.cmake"
    DEPENDS ${STUDIO_LOCALE_INPUTS} "${CMAKE_SOURCE_DIR}/cmake/embed_files.cmake"
    COMMENT "Embed the Studio translations"
    VERBATIM)
add_custom_target(opendbc_studio_locales DEPENDS "${STUDIO_LOCALE_INCLUDE}")
add_dependencies(opendbc opendbc_studio_locales)

# The interface and code fonts, from the pinned Dear ImGui.
set(STUDIO_FONT_DIR "${imgui_SOURCE_DIR}/misc/fonts")
set(STUDIO_FONT_FILES Roboto-Medium.ttf Cousine-Regular.ttf)
set(STUDIO_FONT_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/generated/studio_fonts.inc")
add_custom_command(
    OUTPUT "${STUDIO_FONT_INCLUDE}"
    COMMAND ${CMAKE_COMMAND} -DOUTPUT=${STUDIO_FONT_INCLUDE} -DSOURCE_DIR=${STUDIO_FONT_DIR}
            "-DFILES=${STUDIO_FONT_FILES}" -DARRAY=KStudioFontFiles
            -P "${CMAKE_SOURCE_DIR}/cmake/embed_files.cmake"
    DEPENDS "${STUDIO_FONT_DIR}/Roboto-Medium.ttf" "${STUDIO_FONT_DIR}/Cousine-Regular.ttf"
            "${CMAKE_SOURCE_DIR}/cmake/embed_files.cmake"
    COMMENT "Embed the Studio fonts"
    VERBATIM)
add_custom_target(opendbc_studio_fonts DEPENDS "${STUDIO_FONT_INCLUDE}")
add_dependencies(opendbc opendbc_studio_fonts)
# The bundle ships the runtime manifest.
add_dependencies(opendbc opendbc_runtime_fingerprint)

target_link_libraries(opendbc PRIVATE
    dbc_interpreter
    imhtml
    imgui_texteditor
    imguizmo
    nlohmann_json::nlohmann_json
    opendbc_miniz
)
if(NOT ANDROID AND NOT IOS AND NOT OPENDBC_MACOS_MAS)
    target_link_libraries(opendbc PRIVATE SDL3_shadercross::SDL3_shadercross spirv-cross-core)
endif()

if(IOS OR OPENDBC_MACOS_MAS)
    set(OPENDBC_ACTIVE_BUNDLE_ID "${OPENDBC_BUNDLE_ID}")
else()
    set(OPENDBC_ACTIVE_BUNDLE_ID "${OPENDBC_DESKTOP_BUNDLE_ID}")
endif()

target_compile_definitions(opendbc PRIVATE
    OPENDBC_VERSION_STRING="${OPENDBC_VERSION}"
    OPENDBC_BUNDLE_ID_STRING="${OPENDBC_ACTIVE_BUNDLE_ID}"
)
dbc_enable_warnings(opendbc)

set(OPENDBC_REFERENCE_FILES
    "${CMAKE_SOURCE_DIR}/docs/reference/darkbasic_reference.md"
    "${CMAKE_SOURCE_DIR}/docs/reference/dbpro_reference.md"
    "${CMAKE_SOURCE_DIR}/docs/reference/open-dbc_reference.md")
set(OPENDBC_REPOSITORY_LICENSES
    "${CMAKE_SOURCE_DIR}/LICENSE"
    "${CMAKE_SOURCE_DIR}/licenses/Dark-Basic-Pro-LICENSE.md"
    "${CMAKE_SOURCE_DIR}/licenses/Gradle-wrapper-LICENSE.txt"
    "${CMAKE_SOURCE_DIR}/licenses/MuseScore-General-SoundFont-LICENSE.md"
    "${CMAKE_SOURCE_DIR}/licenses/NotoSans-LICENSE.md"
    "${CMAKE_SOURCE_DIR}/licenses/Roboto-LICENSE.md"
    "${CMAKE_SOURCE_DIR}/licenses/Cousine-LICENSE.md"
    "${CMAKE_SOURCE_DIR}/licenses/stb_image-LICENSE.md"
    "${CMAKE_SOURCE_DIR}/licenses/VintageDreamsWaves-COPYRIGHT.txt")
if(APPLE)
    set_source_files_properties(${OPENDBC_REFERENCE_FILES} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_source_files_properties("${CMAKE_SOURCE_DIR}/licenses/NOTICE.md" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_source_files_properties(${OPENDBC_REPOSITORY_LICENSES} ${OPENDBC_GENERATED_LICENSES}
        PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/licenses")
    set_source_files_properties("${CMAKE_SOURCE_DIR}/resources/editor.png"
        PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_source_files_properties("${OPENDBC_RUNTIME_MANIFEST}"
        PROPERTIES GENERATED TRUE MACOSX_PACKAGE_LOCATION Resources)
    target_sources(opendbc PRIVATE ${OPENDBC_REFERENCE_FILES} "${CMAKE_SOURCE_DIR}/licenses/NOTICE.md"
        "${CMAKE_SOURCE_DIR}/resources/editor.png" "${OPENDBC_RUNTIME_MANIFEST}"
        ${OPENDBC_REPOSITORY_LICENSES} ${OPENDBC_GENERATED_LICENSES})
else()
    foreach(OPENDBC_REFERENCE_FILE IN LISTS OPENDBC_REFERENCE_FILES)
        add_custom_command(TARGET opendbc POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${OPENDBC_REFERENCE_FILE}" "$<TARGET_FILE_DIR:opendbc>"
            COMMENT "Copying OpenDBC reference documentation"
            VERBATIM)
    endforeach()
    add_custom_command(TARGET opendbc POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:opendbc>/licenses"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/licenses/NOTICE.md"
            "$<TARGET_FILE_DIR:opendbc>/NOTICE.md"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/resources/editor.png"
            "$<TARGET_FILE_DIR:opendbc>/editor.png"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${OPENDBC_RUNTIME_MANIFEST}"
            "$<TARGET_FILE_DIR:opendbc>/opendbc-runtime.json"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${OPENDBC_REPOSITORY_LICENSES}
            ${OPENDBC_GENERATED_LICENSES} "$<TARGET_FILE_DIR:opendbc>/licenses"
        COMMENT "Copying OpenDBC notices and dependency licenses" VERBATIM)
endif()

# Desktop exports start from opendbc-runner, which ships inside the Studio product.
if(NOT ANDROID AND NOT IOS AND NOT OPENDBC_MACOS_MAS)
    add_dependencies(opendbc opendbc-runner)
    if(APPLE)
        add_custom_command(TARGET opendbc POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -rf "$<TARGET_BUNDLE_DIR:opendbc>/Contents/Helpers/opendbc-runner.app"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "$<TARGET_BUNDLE_DIR:opendbc-runner>"
                "$<TARGET_BUNDLE_DIR:opendbc>/Contents/Helpers/opendbc-runner.app"
            COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_BUNDLE_DIR:opendbc-runner>/../opendbc-runner-host.json"
                "$<TARGET_BUNDLE_DIR:opendbc>/Contents/Resources/opendbc-runner-host.json"
            COMMENT "Embedding opendbc-runner in the Studio bundle" VERBATIM)
    else()
        add_custom_command(TARGET opendbc POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:opendbc-runner>"
                "$<TARGET_FILE_DIR:opendbc-runner>/opendbc-runner-host.json" "$<TARGET_FILE_DIR:opendbc>"
            COMMENT "Placing opendbc-runner beside the Studio" VERBATIM)
        # PROGRAMS installs the file as built, so its hash still matches the host manifest.
        install(PROGRAMS "$<TARGET_FILE:opendbc-runner>" DESTINATION bin COMPONENT Runtime)
        install(FILES "$<TARGET_FILE_DIR:opendbc-runner>/opendbc-runner-host.json" DESTINATION bin
            COMPONENT Runtime)
    endif()
endif()

if(IOS)
    # --- Sandboxed product: iOS, iPadOS, visionOS, Mac Catalyst -------------
    configure_file(ios/Info.plist.in "${CMAKE_CURRENT_BINARY_DIR}/Info.plist" @ONLY)

    set(STUDIO_IOS_SHADERS ${OPENDBC_CANONICAL_SHADERS})
    set_source_files_properties(${STUDIO_IOS_SHADERS} PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources/shaders")

    target_sources(opendbc PRIVATE ${STUDIO_IOS_SHADERS})

    set_target_properties(opendbc PROPERTIES
        BUNDLE TRUE
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info.plist"
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "${OPENDBC_BUNDLE_ID}"
        XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
        # 16.3 is the first release whose libc++ formats floating-point numbers with std::to_chars.
        XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET "16.3"
        # Native macOS MAS ships separately under OPENDBC_BUNDLE_ID, so Catalyst stays off on iOS.
        XCODE_ATTRIBUTE_SUPPORTS_MACCATALYST "NO"
        XCODE_ATTRIBUTE_SUPPORTS_XR_DESIGNED_FOR_IPHONE_IPAD "YES"
        # Without these an archive holds no app, and there is nothing to send to the App Store.
        XCODE_ATTRIBUTE_SKIP_INSTALL "NO"
        XCODE_ATTRIBUTE_INSTALL_PATH "$(LOCAL_APPS_DIR)"
        XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED "${OPENDBC_IOS_SIGNING_ALLOWED}"
        XCODE_ATTRIBUTE_CODE_SIGN_STYLE "Automatic"
        XCODE_ATTRIBUTE_DEVELOPMENT_TEAM "${OPENDBC_IOS_TEAM_ID}"
        XCODE_GENERATE_SCHEME ON
    )

    set_source_files_properties("${STUDIO_SAMPLE_STAGE}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(opendbc PRIVATE "${STUDIO_SAMPLE_STAGE}")

    # The App Store refuses an app without an icon, and an icon with transparency. The catalogue is
    # built from the desktop icon; a round trip through JPEG is how sips drops the alpha channel.
    set(STUDIO_IOS_ASSETS "${CMAKE_CURRENT_BINARY_DIR}/Assets.xcassets")
    set(STUDIO_IOS_ICONSET "${STUDIO_IOS_ASSETS}/AppIcon.appiconset")
    file(MAKE_DIRECTORY "${STUDIO_IOS_ICONSET}")
    execute_process(
        COMMAND /usr/bin/sips -s format jpeg -s formatOptions 100 "${CMAKE_SOURCE_DIR}/resources/editor.png"
                --out "${CMAKE_CURRENT_BINARY_DIR}/AppIcon.jpg"
        COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
    execute_process(
        COMMAND /usr/bin/sips -s format png "${CMAKE_CURRENT_BINARY_DIR}/AppIcon.jpg"
                --out "${STUDIO_IOS_ICONSET}/AppIcon.png"
        COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
    file(WRITE "${STUDIO_IOS_ASSETS}/Contents.json" "{\"info\": {\"author\": \"xcode\", \"version\": 1}}\n")
    file(WRITE "${STUDIO_IOS_ICONSET}/Contents.json"
        "{\"images\": [{\"filename\": \"AppIcon.png\", \"idiom\": \"universal\", \"platform\": \"ios\", "
        "\"size\": \"1024x1024\"}], \"info\": {\"author\": \"xcode\", \"version\": 1}}\n")
    # The launch screen named in Info.plist: the logo, a third of its pixels wide in points, on the
    # Studio's own dark background, so that starting does not flash white.
    set(STUDIO_IOS_LAUNCH_LOGO "${STUDIO_IOS_ASSETS}/LaunchLogo.imageset")
    set(STUDIO_IOS_LAUNCH_COLOR "${STUDIO_IOS_ASSETS}/LaunchBackground.colorset")
    file(MAKE_DIRECTORY "${STUDIO_IOS_LAUNCH_LOGO}" "${STUDIO_IOS_LAUNCH_COLOR}")
    execute_process(
        COMMAND /usr/bin/sips -Z 660 "${CMAKE_SOURCE_DIR}/resources/branding/logo_stacked.png"
                --out "${STUDIO_IOS_LAUNCH_LOGO}/LaunchLogo.png"
        COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
    file(WRITE "${STUDIO_IOS_LAUNCH_LOGO}/Contents.json"
        "{\"images\": [{\"filename\": \"LaunchLogo.png\", \"idiom\": \"universal\", \"scale\": \"3x\"}], "
        "\"info\": {\"author\": \"xcode\", \"version\": 1}}\n")
    file(WRITE "${STUDIO_IOS_LAUNCH_COLOR}/Contents.json"
        "{\"colors\": [{\"idiom\": \"universal\", \"color\": {\"color-space\": \"srgb\", \"components\": "
        "{\"red\": \"0x2D\", \"green\": \"0x30\", \"blue\": \"0x34\", \"alpha\": \"1.000\"}}}], "
        "\"info\": {\"author\": \"xcode\", \"version\": 1}}\n")
    set_source_files_properties("${STUDIO_IOS_ASSETS}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(opendbc PRIVATE "${STUDIO_IOS_ASSETS}")

    # App Store Connect refuses an upload whose required-reason APIs are not declared.
    set(STUDIO_IOS_PRIVACY "${CMAKE_CURRENT_SOURCE_DIR}/ios/PrivacyInfo.xcprivacy")
    set_source_files_properties("${STUDIO_IOS_PRIVACY}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(opendbc PRIVATE "${STUDIO_IOS_PRIVACY}")
    set_target_properties(opendbc PROPERTIES XCODE_ATTRIBUTE_ASSETCATALOG_COMPILER_APPICON_NAME "AppIcon")
elseif(OPENDBC_MACOS_MAS)
    # --- Sandboxed Mac App Store / TestFlight product -----------------------
    set(OPENDBC_MICROPHONE_USAGE "Programs run from OpenDBC can record sound from the microphone.")
    configure_file("${CMAKE_SOURCE_DIR}/resources/macos/Info.plist.in"
        "${CMAKE_CURRENT_BINARY_DIR}/macos-Info.plist.in" @ONLY)

    set(STUDIO_MAS_SHADERS ${OPENDBC_CANONICAL_SHADERS})
    list(FILTER STUDIO_MAS_SHADERS INCLUDE REGEX "\\.msl$")
    set_source_files_properties(${STUDIO_MAS_SHADERS} PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources/shaders")
    target_sources(opendbc PRIVATE ${STUDIO_MAS_SHADERS})

    set_source_files_properties("${STUDIO_SAMPLE_STAGE}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(opendbc PRIVATE "${STUDIO_SAMPLE_STAGE}")

    # Generate the macOS AppIcon asset catalogue from resources/editor.png so Xcode compiles Assets.car.
    set(STUDIO_MACOS_ASSETS "${CMAKE_CURRENT_BINARY_DIR}/Assets.xcassets")
    set(STUDIO_MACOS_ICONSET "${STUDIO_MACOS_ASSETS}/AppIcon.appiconset")
    file(MAKE_DIRECTORY "${STUDIO_MACOS_ICONSET}")
    set(STUDIO_MACOS_ICON_SPECS
        "16x16|1x|16|icon_16x16.png"
        "16x16|2x|32|icon_16x16@2x.png"
        "32x32|1x|32|icon_32x32.png"
        "32x32|2x|64|icon_32x32@2x.png"
        "128x128|1x|128|icon_128x128.png"
        "128x128|2x|256|icon_128x128@2x.png"
        "256x256|1x|256|icon_256x256.png"
        "256x256|2x|512|icon_256x256@2x.png"
        "512x512|1x|512|icon_512x512.png"
        "512x512|2x|1024|icon_512x512@2x.png")
    set(STUDIO_MACOS_ICON_JSON_ENTRIES)
    foreach(STUDIO_ICON_SPEC IN LISTS STUDIO_MACOS_ICON_SPECS)
        string(REPLACE "|" ";" STUDIO_ICON_PARTS "${STUDIO_ICON_SPEC}")
        list(GET STUDIO_ICON_PARTS 0 STUDIO_ICON_SIZE)
        list(GET STUDIO_ICON_PARTS 1 STUDIO_ICON_SCALE)
        list(GET STUDIO_ICON_PARTS 2 STUDIO_ICON_PIXELS)
        list(GET STUDIO_ICON_PARTS 3 STUDIO_ICON_FILE)
        execute_process(
            COMMAND /usr/bin/sips -z "${STUDIO_ICON_PIXELS}" "${STUDIO_ICON_PIXELS}"
                    "${CMAKE_SOURCE_DIR}/resources/editor.png"
                    --out "${STUDIO_MACOS_ICONSET}/${STUDIO_ICON_FILE}"
            COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
        list(APPEND STUDIO_MACOS_ICON_JSON_ENTRIES
            "{\"filename\": \"${STUDIO_ICON_FILE}\", \"idiom\": \"mac\", \"scale\": \"${STUDIO_ICON_SCALE}\", \"size\": \"${STUDIO_ICON_SIZE}\"}")
    endforeach()
    string(JOIN ",\n    " STUDIO_MACOS_ICON_JSON_BODY ${STUDIO_MACOS_ICON_JSON_ENTRIES})
    file(WRITE "${STUDIO_MACOS_ASSETS}/Contents.json" "{\"info\": {\"author\": \"xcode\", \"version\": 1}}\n")
    file(WRITE "${STUDIO_MACOS_ICONSET}/Contents.json"
        "{\n  \"images\": [\n    ${STUDIO_MACOS_ICON_JSON_BODY}\n  ],\n  \"info\": {\"author\": \"xcode\", \"version\": 1}\n}\n")
    set_source_files_properties("${STUDIO_MACOS_ASSETS}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(opendbc PRIVATE "${STUDIO_MACOS_ASSETS}")

    set(STUDIO_MACOS_PRIVACY "${CMAKE_CURRENT_SOURCE_DIR}/ios/PrivacyInfo.xcprivacy")
    set_source_files_properties("${STUDIO_MACOS_PRIVACY}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(opendbc PRIVATE "${STUDIO_MACOS_PRIVACY}")

    set_target_properties(opendbc PROPERTIES
        BUNDLE TRUE
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/macos-Info.plist.in"
        MACOSX_BUNDLE_COPYRIGHT "Copyright (c) 2026 Yannick Comte"
        MACOSX_BUNDLE_BUNDLE_NAME "OpenDBC"
        MACOSX_BUNDLE_GUI_IDENTIFIER "${OPENDBC_BUNDLE_ID}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${OPENDBC_BUILD_NUMBER}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${OPENDBC_VERSION}"
        MACOSX_BUNDLE_ICON_FILE "AppIcon"
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "${OPENDBC_BUNDLE_ID}"
        XCODE_ATTRIBUTE_MARKETING_VERSION "${OPENDBC_VERSION}"
        XCODE_ATTRIBUTE_CURRENT_PROJECT_VERSION "${OPENDBC_BUILD_NUMBER}"
        XCODE_ATTRIBUTE_ASSETCATALOG_COMPILER_APPICON_NAME "AppIcon"
        XCODE_ATTRIBUTE_CODE_SIGN_ENTITLEMENTS "${CMAKE_SOURCE_DIR}/resources/macos/opendbc-mas.entitlements"
        XCODE_ATTRIBUTE_ENABLE_APP_SANDBOX "YES"
        XCODE_ATTRIBUTE_ENABLE_HARDENED_RUNTIME "YES"
        XCODE_ATTRIBUTE_SKIP_INSTALL "NO"
        XCODE_ATTRIBUTE_INSTALL_PATH "$(LOCAL_APPS_DIR)"
        XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED "${OPENDBC_IOS_SIGNING_ALLOWED}"
        XCODE_ATTRIBUTE_CODE_SIGN_STYLE "Automatic"
        XCODE_ATTRIBUTE_DEVELOPMENT_TEAM "${OPENDBC_IOS_TEAM_ID}"
        XCODE_ATTRIBUTE_DEAD_CODE_STRIPPING "YES"
        XCODE_GENERATE_SCHEME ON
    )
    target_link_options(opendbc PRIVATE "LINKER:-dead_strip")
elseif(APPLE)
    # --- Full product: signed outside the App Store, drives the toolchains --
    # configure_file fills the @VAR@ values; the ${MACOSX_BUNDLE_*} ones come from the target properties.
    set(OPENDBC_MICROPHONE_USAGE "Programs run from OpenDBC can record sound from the microphone.")
    configure_file("${CMAKE_SOURCE_DIR}/resources/macos/Info.plist.in"
        "${CMAKE_CURRENT_BINARY_DIR}/macos-Info.plist.in" @ONLY)
    set_target_properties(opendbc PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/macos-Info.plist.in"
        MACOSX_BUNDLE_COPYRIGHT "Copyright (c) 2026 Yannick Comte"
        MACOSX_BUNDLE_BUNDLE_NAME "OpenDBC"
        MACOSX_BUNDLE_GUI_IDENTIFIER "${OPENDBC_DESKTOP_BUNDLE_ID}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${OPENDBC_BUILD_NUMBER}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${OPENDBC_VERSION}"
        MACOSX_BUNDLE_ICON_FILE "editor.icns"
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "${OPENDBC_DESKTOP_BUNDLE_ID}"
        XCODE_ATTRIBUTE_CODE_SIGN_STYLE "Automatic"
        XCODE_ATTRIBUTE_DEVELOPMENT_TEAM "${OPENDBC_IOS_TEAM_ID}"
        XCODE_GENERATE_SCHEME ON
    )
    # Touch the .app bundle to flush the macOS icon cache after each build
    add_custom_command(TARGET opendbc POST_BUILD
        COMMAND touch "$<TARGET_BUNDLE_DIR:opendbc>"
        VERBATIM
    )
endif()

set(OPENDBC_IOS_RUNTIME_LIBRARY "" CACHE FILEPATH "Qualified iOS libOpenDBCRuntime.a (ios-runtime preset)")
set(OPENDBC_IOS_SIMULATOR_RUNTIME_LIBRARY "" CACHE FILEPATH
    "Qualified iOS Simulator libOpenDBCRuntime.a (ios-simulator-runtime preset)")
set(OPENDBC_ANDROID_EXPORT_HOST_LIBRARY "" CACHE FILEPATH "Qualified Android arm64-v8a libmain.so export host")

function(opendbc_require_matching_host HOST_MANIFEST HOST_BINARY DESCRIPTION)
    if(NOT EXISTS "${HOST_MANIFEST}" OR IS_SYMLINK "${HOST_MANIFEST}")
        message(FATAL_ERROR "${DESCRIPTION} has no regular host manifest")
    endif()
    file(SHA256 "${OPENDBC_RUNTIME_MANIFEST}" OPENDBC_LOCAL_RUNTIME_MANIFEST_HASH)
    file(SHA256 "${HOST_BINARY}" OPENDBC_ACTUAL_HOST_BINARY_HASH)
    file(READ "${HOST_MANIFEST}" OPENDBC_HOST_MANIFEST_JSON)
    string(JSON OPENDBC_HOST_MANIFEST_FORMAT ERROR_VARIABLE OPENDBC_HOST_MANIFEST_ERROR
        GET "${OPENDBC_HOST_MANIFEST_JSON}" format)
    string(JSON OPENDBC_HOST_RUNTIME_MANIFEST_HASH ERROR_VARIABLE OPENDBC_HOST_RUNTIME_ERROR
        GET "${OPENDBC_HOST_MANIFEST_JSON}" runtime_manifest_sha256)
    string(JSON OPENDBC_HOST_BINARY_HASH ERROR_VARIABLE OPENDBC_HOST_BINARY_ERROR
        GET "${OPENDBC_HOST_MANIFEST_JSON}" binary_sha256)
    if(OPENDBC_HOST_MANIFEST_ERROR OR OPENDBC_HOST_RUNTIME_ERROR OR OPENDBC_HOST_BINARY_ERROR OR
       NOT OPENDBC_HOST_MANIFEST_FORMAT EQUAL 1 OR
       NOT OPENDBC_LOCAL_RUNTIME_MANIFEST_HASH STREQUAL OPENDBC_HOST_RUNTIME_MANIFEST_HASH OR
       NOT OPENDBC_ACTUAL_HOST_BINARY_HASH STREQUAL OPENDBC_HOST_BINARY_HASH)
        message(FATAL_ERROR "${DESCRIPTION} was not built from the current OpenDBC runtime sources")
    endif()
endfunction()

function(opendbc_require_android_system_dependencies HOST_MANIFEST DESCRIPTION)
    file(READ "${HOST_MANIFEST}" OPENDBC_ANDROID_HOST_MANIFEST_JSON)
    string(JSON OPENDBC_ANDROID_NEEDED_COUNT ERROR_VARIABLE OPENDBC_ANDROID_NEEDED_ERROR
        LENGTH "${OPENDBC_ANDROID_HOST_MANIFEST_JSON}" needed)
    if(OPENDBC_ANDROID_NEEDED_ERROR)
        message(FATAL_ERROR "${DESCRIPTION} has no Android dependency inventory")
    endif()
    if(OPENDBC_ANDROID_NEEDED_COUNT GREATER 0)
        math(EXPR OPENDBC_ANDROID_NEEDED_LAST "${OPENDBC_ANDROID_NEEDED_COUNT} - 1")
        foreach(OPENDBC_ANDROID_NEEDED_INDEX RANGE ${OPENDBC_ANDROID_NEEDED_LAST})
            string(JSON OPENDBC_ANDROID_NEEDED GET "${OPENDBC_ANDROID_HOST_MANIFEST_JSON}"
                needed ${OPENDBC_ANDROID_NEEDED_INDEX})
            if(NOT OPENDBC_ANDROID_NEEDED MATCHES
               "^(libandroid|libc|libdl|liblog|libm|libOpenSLES|libz)\\.so$")
                message(FATAL_ERROR
                    "${DESCRIPTION} has forbidden dependency ${OPENDBC_ANDROID_NEEDED}")
            endif()
        endforeach()
    endif()
endfunction()

function(opendbc_require_canonical_host_shaders HOST_ROOT DESCRIPTION)
    foreach(OPENDBC_SOURCE_SHADER IN LISTS OPENDBC_CANONICAL_SHADERS)
        get_filename_component(OPENDBC_SHADER_NAME "${OPENDBC_SOURCE_SHADER}" NAME)
        set(OPENDBC_HOST_SHADER "${HOST_ROOT}/shaders/${OPENDBC_SHADER_NAME}")
        if(NOT EXISTS "${OPENDBC_HOST_SHADER}" OR IS_SYMLINK "${OPENDBC_HOST_SHADER}")
            message(FATAL_ERROR "${DESCRIPTION} has no regular ${OPENDBC_SHADER_NAME}")
        endif()
        file(SHA256 "${OPENDBC_HOST_SHADER}" OPENDBC_HOST_SHADER_HASH)
        file(SHA256 "${OPENDBC_SOURCE_SHADER}" OPENDBC_SOURCE_SHADER_HASH)
        if(NOT OPENDBC_HOST_SHADER_HASH STREQUAL OPENDBC_SOURCE_SHADER_HASH)
            message(FATAL_ERROR "${DESCRIPTION} does not contain the canonical OpenDBC shaders")
        endif()
    endforeach()
endfunction()

if(NOT IOS AND NOT ANDROID AND NOT OPENDBC_MACOS_MAS)
    # iOS exports are Xcode projects linking an xcframework of the two runtime archives.
    if(APPLE AND (OPENDBC_IOS_RUNTIME_LIBRARY OR OPENDBC_IOS_SIMULATOR_RUNTIME_LIBRARY))
        if(NOT OPENDBC_IOS_RUNTIME_LIBRARY OR NOT OPENDBC_IOS_SIMULATOR_RUNTIME_LIBRARY)
            message(FATAL_ERROR
                "iOS exports need both OPENDBC_IOS_RUNTIME_LIBRARY and OPENDBC_IOS_SIMULATOR_RUNTIME_LIBRARY")
        endif()
        foreach(OPENDBC_IOS_VARIANT IN ITEMS DEVICE SIMULATOR)
            if(OPENDBC_IOS_VARIANT STREQUAL "DEVICE")
                set(OPENDBC_IOS_LIBRARY "${OPENDBC_IOS_RUNTIME_LIBRARY}")
                set(OPENDBC_IOS_PLATFORM 2)
            else()
                set(OPENDBC_IOS_LIBRARY "${OPENDBC_IOS_SIMULATOR_RUNTIME_LIBRARY}")
                set(OPENDBC_IOS_PLATFORM 7)
            endif()
            if(NOT EXISTS "${OPENDBC_IOS_LIBRARY}" OR IS_DIRECTORY "${OPENDBC_IOS_LIBRARY}" OR
               IS_SYMLINK "${OPENDBC_IOS_LIBRARY}")
                message(FATAL_ERROR "${OPENDBC_IOS_LIBRARY} is not a regular libOpenDBCRuntime.a")
            endif()
            opendbc_require_matching_host("${OPENDBC_IOS_LIBRARY}.opendbc-host.json" "${OPENDBC_IOS_LIBRARY}"
                "${OPENDBC_IOS_LIBRARY}")
            # LC_BUILD_VERSION names the platform: 2 for iOS devices, 7 for the iOS Simulator.
            execute_process(COMMAND /usr/bin/xcrun otool -l "${OPENDBC_IOS_LIBRARY}"
                RESULT_VARIABLE OPENDBC_IOS_OTOOL_STATUS OUTPUT_VARIABLE OPENDBC_IOS_LOAD_COMMANDS)
            if(NOT OPENDBC_IOS_OTOOL_STATUS EQUAL 0 OR
               NOT OPENDBC_IOS_LOAD_COMMANDS MATCHES "platform ${OPENDBC_IOS_PLATFORM}\n")
                message(FATAL_ERROR "${OPENDBC_IOS_LIBRARY} was not built for the expected iOS platform")
            endif()
        endforeach()
        get_filename_component(OPENDBC_IOS_RUNTIME_DIRECTORY "${OPENDBC_IOS_RUNTIME_LIBRARY}" DIRECTORY)
        set(OPENDBC_IOS_HOST_OUTPUT "$<TARGET_BUNDLE_DIR:opendbc>/Contents/Resources/export-hosts/ios")
        add_custom_command(TARGET opendbc POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -rf "${OPENDBC_IOS_HOST_OUTPUT}"
            COMMAND /usr/bin/xcrun xcodebuild -create-xcframework
                -library "${OPENDBC_IOS_RUNTIME_LIBRARY}" -library "${OPENDBC_IOS_SIMULATOR_RUNTIME_LIBRARY}"
                -output "${OPENDBC_IOS_HOST_OUTPUT}/OpenDBCRuntime.xcframework"
            COMMAND ${CMAKE_COMMAND} -E copy "${OPENDBC_IOS_RUNTIME_LIBRARY}.opendbc-host.json"
                "${OPENDBC_IOS_HOST_OUTPUT}/opendbc-host-ios.json"
            COMMAND ${CMAKE_COMMAND} -E copy "${OPENDBC_IOS_SIMULATOR_RUNTIME_LIBRARY}.opendbc-host.json"
                "${OPENDBC_IOS_HOST_OUTPUT}/opendbc-host-ios-simulator.json"
            COMMAND ${CMAKE_COMMAND} -E copy "${OPENDBC_IOS_RUNTIME_DIRECTORY}/OpenDBCRuntime.xcconfig"
                "${OPENDBC_IOS_HOST_OUTPUT}/OpenDBCRuntime.xcconfig"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/examples/ios/export-template"
                "${OPENDBC_IOS_HOST_OUTPUT}/template"
            COMMENT "Embedding the qualified iOS runtime and Xcode template" VERBATIM)
    endif()
    if(OPENDBC_ANDROID_EXPORT_HOST_LIBRARY)
        if(NOT EXISTS "${OPENDBC_ANDROID_EXPORT_HOST_LIBRARY}" OR
           IS_DIRECTORY "${OPENDBC_ANDROID_EXPORT_HOST_LIBRARY}" OR
           IS_SYMLINK "${OPENDBC_ANDROID_EXPORT_HOST_LIBRARY}")
            message(FATAL_ERROR
                "OPENDBC_ANDROID_EXPORT_HOST_LIBRARY must be a regular non-symlink file")
        endif()
        file(READ "${OPENDBC_ANDROID_EXPORT_HOST_LIBRARY}" OPENDBC_ANDROID_HOST_HEADER
            OFFSET 0 LIMIT 20 HEX)
        string(TOLOWER "${OPENDBC_ANDROID_HOST_HEADER}" OPENDBC_ANDROID_HOST_HEADER)
        string(LENGTH "${OPENDBC_ANDROID_HOST_HEADER}" OPENDBC_ANDROID_HOST_HEADER_LENGTH)
        if(OPENDBC_ANDROID_HOST_HEADER_LENGTH LESS 40)
            message(FATAL_ERROR "OPENDBC_ANDROID_EXPORT_HOST_LIBRARY has a truncated ELF header")
        endif()
        string(SUBSTRING "${OPENDBC_ANDROID_HOST_HEADER}" 0 14 OPENDBC_ANDROID_HOST_IDENT)
        string(SUBSTRING "${OPENDBC_ANDROID_HOST_HEADER}" 36 4 OPENDBC_ANDROID_HOST_MACHINE)
        if(NOT OPENDBC_ANDROID_HOST_IDENT STREQUAL "7f454c46020101" OR
           NOT OPENDBC_ANDROID_HOST_MACHINE STREQUAL "b700")
            message(FATAL_ERROR
                "OPENDBC_ANDROID_EXPORT_HOST_LIBRARY must be an ELF64 little-endian AArch64 library")
        endif()
        get_filename_component(OPENDBC_ANDROID_EXPORT_HOST_DIRECTORY
            "${OPENDBC_ANDROID_EXPORT_HOST_LIBRARY}" DIRECTORY)
        opendbc_require_matching_host("${OPENDBC_ANDROID_EXPORT_HOST_DIRECTORY}/opendbc-host.json"
            "${OPENDBC_ANDROID_EXPORT_HOST_LIBRARY}" "OPENDBC_ANDROID_EXPORT_HOST_LIBRARY")
        opendbc_require_android_system_dependencies(
            "${OPENDBC_ANDROID_EXPORT_HOST_DIRECTORY}/opendbc-host.json"
            "OPENDBC_ANDROID_EXPORT_HOST_LIBRARY")
        if(APPLE)
            set(OPENDBC_ANDROID_TEMPLATE_OUTPUT
                "$<TARGET_BUNDLE_DIR:opendbc>/Contents/Resources/export-hosts/android/template")
        else()
            set(OPENDBC_ANDROID_TEMPLATE_OUTPUT "$<TARGET_FILE_DIR:opendbc>/export-hosts/android/template")
        endif()
        add_custom_command(TARGET opendbc POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_SOURCE_DIR}/examples/android/export-template" "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}"
            COMMAND ${CMAKE_COMMAND} -E remove_directory "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}/.gradle"
            COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_SOURCE_DIR}/examples/android/gradlew"
                "${CMAKE_SOURCE_DIR}/examples/android/gradlew.bat" "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}/gradle/wrapper"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/examples/android/gradle/wrapper"
                "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}/gradle/wrapper"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${sdl3_SOURCE_DIR}/android-project/app/src/main/java"
                "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}/app/src/main/java"
            COMMAND ${CMAKE_COMMAND} -E make_directory
                "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}/app/src/main/jniLibs/arm64-v8a"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${OPENDBC_ANDROID_EXPORT_HOST_LIBRARY}"
                "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}/app/src/main/jniLibs/arm64-v8a/libmain.so"
            COMMAND ${CMAKE_COMMAND} -E make_directory
                "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}/app/src/main/assets/shaders"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${OPENDBC_CANONICAL_SHADERS}
                "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}/app/src/main/assets/shaders"
            COMMAND ${CMAKE_COMMAND} -E make_directory
                "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}/app/src/main/assets/licenses"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/licenses/NOTICE.md"
                "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}/app/src/main/assets/NOTICE.md"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${OPENDBC_RUNTIME_MANIFEST}"
                "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}/app/src/main/assets/opendbc-runtime.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${OPENDBC_ANDROID_EXPORT_HOST_DIRECTORY}/opendbc-host.json"
                "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}/app/src/main/assets/opendbc-host.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${OPENDBC_REPOSITORY_LICENSES}
                ${OPENDBC_GENERATED_LICENSES}
                "${OPENDBC_ANDROID_TEMPLATE_OUTPUT}/app/src/main/assets/licenses"
            COMMENT "Embedding the qualified Android export host" VERBATIM)
    endif()
endif()

if(APPLE AND NOT IOS AND NOT OPENDBC_MACOS_MAS)
    add_custom_command(TARGET opendbc POST_BUILD
        COMMAND /usr/bin/codesign --force --sign - --timestamp=none
            --entitlements "${CMAKE_SOURCE_DIR}/resources/macos/opendbc.entitlements"
            "$<TARGET_BUNDLE_DIR:opendbc>"
        COMMENT "Ad-hoc signing the complete OpenDBC bundle"
        VERBATIM)
endif()

if(NOT IOS AND NOT ANDROID AND NOT OPENDBC_MACOS_MAS)
    install(TARGETS opendbc
        BUNDLE DESTINATION . COMPONENT Runtime
        RUNTIME DESTINATION bin COMPONENT Runtime)
    if(NOT APPLE)
        if(TARGET openxr_loader)
            if(WIN32)
                install(FILES "$<TARGET_FILE:openxr_loader>" DESTINATION bin COMPONENT Runtime)
            else()
                install(FILES "$<TARGET_FILE:openxr_loader>" DESTINATION bin
                    RENAME "$<TARGET_SONAME_FILE_NAME:openxr_loader>" COMPONENT Runtime)
            endif()
        endif()
        install(FILES ${OPENDBC_REFERENCE_FILES} DESTINATION bin COMPONENT Runtime)
        install(FILES ${OPENDBC_CANONICAL_SHADERS} DESTINATION bin/shaders COMPONENT Runtime)
        install(FILES "${CMAKE_SOURCE_DIR}/licenses/NOTICE.md" DESTINATION bin COMPONENT Runtime)
        install(FILES "${CMAKE_SOURCE_DIR}/resources/editor.png" DESTINATION bin COMPONENT Runtime)
        install(DIRECTORY "${STUDIO_ASSET_LIBRARY}" DESTINATION bin COMPONENT Runtime)
        install(FILES "${OPENDBC_RUNTIME_MANIFEST}" DESTINATION bin COMPONENT Runtime)
        install(FILES ${OPENDBC_REPOSITORY_LICENSES} ${OPENDBC_GENERATED_LICENSES}
            DESTINATION bin/licenses COMPONENT Runtime)
        if(OPENDBC_ANDROID_EXPORT_HOST_LIBRARY)
            install(DIRECTORY "${CMAKE_SOURCE_DIR}/examples/android/export-template/"
                DESTINATION bin/export-hosts/android/template COMPONENT Runtime
                PATTERN ".gradle" EXCLUDE)
            install(PROGRAMS "${CMAKE_SOURCE_DIR}/examples/android/gradlew"
                DESTINATION bin/export-hosts/android/template COMPONENT Runtime)
            install(FILES "${CMAKE_SOURCE_DIR}/examples/android/gradlew.bat"
                DESTINATION bin/export-hosts/android/template COMPONENT Runtime)
            install(DIRECTORY "${CMAKE_SOURCE_DIR}/examples/android/gradle/wrapper"
                DESTINATION bin/export-hosts/android/template/gradle COMPONENT Runtime)
            install(DIRECTORY "${sdl3_SOURCE_DIR}/android-project/app/src/main/java/"
                DESTINATION bin/export-hosts/android/template/app/src/main/java COMPONENT Runtime)
            install(FILES "${OPENDBC_ANDROID_EXPORT_HOST_LIBRARY}"
                DESTINATION bin/export-hosts/android/template/app/src/main/jniLibs/arm64-v8a
                RENAME libmain.so COMPONENT Runtime)
            install(FILES ${OPENDBC_CANONICAL_SHADERS}
                DESTINATION bin/export-hosts/android/template/app/src/main/assets/shaders
                COMPONENT Runtime)
            install(FILES "${CMAKE_SOURCE_DIR}/licenses/NOTICE.md"
                DESTINATION bin/export-hosts/android/template/app/src/main/assets COMPONENT Runtime)
            install(FILES "${OPENDBC_RUNTIME_MANIFEST}"
                DESTINATION bin/export-hosts/android/template/app/src/main/assets COMPONENT Runtime)
            install(FILES "${OPENDBC_ANDROID_EXPORT_HOST_DIRECTORY}/opendbc-host.json"
                DESTINATION bin/export-hosts/android/template/app/src/main/assets COMPONENT Runtime)
            install(FILES ${OPENDBC_REPOSITORY_LICENSES} ${OPENDBC_GENERATED_LICENSES}
                DESTINATION bin/export-hosts/android/template/app/src/main/assets/licenses COMPONENT Runtime)
        endif()
    endif()
endif()

# --- Android Studio app: the library above, SDL's Java side and the bundled files as one APK -----
if(ANDROID)
    set(OPENDBC_ANDROID_APPLICATION_ID "net.demonixis.opendbc" CACHE STRING "Application id of the Android Studio")
    set(OPENDBC_ANDROID_KEYSTORE "" CACHE FILEPATH
        "Keystore signing the Android Studio; empty signs with the debug key. Passwords come from OPENDBC_ANDROID_KEYSTORE_PASSWORD and OPENDBC_ANDROID_KEY_PASSWORD")
    set(OPENDBC_ANDROID_KEY_ALIAS "" CACHE STRING "Key alias inside OPENDBC_ANDROID_KEYSTORE")
    if(DEFINED ENV{ANDROID_HOME} AND IS_DIRECTORY "$ENV{ANDROID_HOME}")
        set(OPENDBC_ANDROID_SDK "$ENV{ANDROID_HOME}")
    else()
        # The NDK lies in <sdk>/ndk/<version>.
        get_filename_component(OPENDBC_ANDROID_SDK "${CMAKE_ANDROID_NDK}/../.." ABSOLUTE)
    endif()
    file(TO_CMAKE_PATH "${OPENDBC_ANDROID_SDK}" OPENDBC_ANDROID_SDK)

    set(STUDIO_ANDROID_PROJECT "${CMAKE_BINARY_DIR}/studio-android")
    set(STUDIO_ANDROID_MAIN "${STUDIO_ANDROID_PROJECT}/app/src/main")
    set(STUDIO_ANDROID_ASSETS "${STUDIO_ANDROID_MAIN}/assets")
    set(STUDIO_ANDROID_APK "${CMAKE_BINARY_DIR}/OpenDBC-Studio.apk")
    file(MAKE_DIRECTORY "${STUDIO_ANDROID_PROJECT}")
    file(WRITE "${STUDIO_ANDROID_PROJECT}/studio.properties"
        "applicationId=${OPENDBC_ANDROID_APPLICATION_ID}\n"
        "versionName=${OPENDBC_VERSION}\n"
        "versionCode=${OPENDBC_BUILD_NUMBER}\n"
        "keystorePath=${OPENDBC_ANDROID_KEYSTORE}\n"
        "keyAlias=${OPENDBC_ANDROID_KEY_ALIAS}\n")
    file(WRITE "${STUDIO_ANDROID_PROJECT}/local.properties" "sdk.dir=${OPENDBC_ANDROID_SDK}\n")
    list(TRANSFORM OPENDBC_REFERENCE_FILES REPLACE ".*/" "" OUTPUT_VARIABLE STUDIO_ANDROID_REFERENCE_NAMES)

    add_custom_target(opendbc_android_apk
        # Stale assets and classes of an earlier build must not ship.
        COMMAND ${CMAKE_COMMAND} -E remove_directory "${STUDIO_ANDROID_MAIN}"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/android" "${STUDIO_ANDROID_PROJECT}"
        COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_SOURCE_DIR}/examples/android/gradlew"
            "${CMAKE_SOURCE_DIR}/examples/android/gradlew.bat" "${STUDIO_ANDROID_PROJECT}"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/examples/android/gradle/wrapper"
            "${STUDIO_ANDROID_PROJECT}/gradle/wrapper"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${sdl3_SOURCE_DIR}/android-project/app/src/main/java"
            "${STUDIO_ANDROID_MAIN}/java"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${STUDIO_ANDROID_MAIN}/jniLibs/arm64-v8a"
            "${STUDIO_ANDROID_MAIN}/res/mipmap-xxxhdpi" "${STUDIO_ANDROID_ASSETS}/shaders"
            "${STUDIO_ANDROID_ASSETS}/licenses"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:opendbc>"
            "${STUDIO_ANDROID_MAIN}/jniLibs/arm64-v8a/libmain.so"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/resources/editor.png"
            "${STUDIO_ANDROID_MAIN}/res/mipmap-xxxhdpi/ic_launcher.png"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${OPENDBC_CANONICAL_SHADERS} "${STUDIO_ANDROID_ASSETS}/shaders"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${STUDIO_SAMPLE_STAGE}" "${STUDIO_ANDROID_ASSETS}/samples"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${STUDIO_ASSET_LIBRARY}" "${STUDIO_ANDROID_ASSETS}/asset_library"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${OPENDBC_REFERENCE_FILES} "${CMAKE_SOURCE_DIR}/licenses/NOTICE.md"
            "${OPENDBC_RUNTIME_MANIFEST}" "${STUDIO_ANDROID_ASSETS}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${OPENDBC_REPOSITORY_LICENSES} ${OPENDBC_GENERATED_LICENSES}
            "${STUDIO_ANDROID_ASSETS}/licenses"
        COMMAND ${CMAKE_COMMAND} "-DASSETS=${STUDIO_ANDROID_ASSETS}" "-DFOLDERS=samples;asset_library"
            "-DFILES=${STUDIO_ANDROID_REFERENCE_NAMES}" -P "${CMAKE_SOURCE_DIR}/cmake/write_resource_list.cmake"
        COMMAND ${CMAKE_COMMAND} -E chdir "${STUDIO_ANDROID_PROJECT}"
            ${CMAKE_COMMAND} -E env "ANDROID_HOME=${OPENDBC_ANDROID_SDK}" sh ./gradlew --quiet assembleRelease
        COMMAND ${CMAKE_COMMAND} -E copy "${STUDIO_ANDROID_PROJECT}/app/build/outputs/apk/release/app-release.apk"
            "${STUDIO_ANDROID_APK}"
        DEPENDS opendbc opendbc_shaders
        COMMENT "Packaging the Android Studio as ${STUDIO_ANDROID_APK}"
        VERBATIM)
endif()

# The experimental SwiftUI Studio, a second app beside the Dear ImGui one.
if(IOS)
    include(swiftui/studio_swiftui.cmake)
endif()
