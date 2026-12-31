if(NOT DEFINED OPENDBC_SHADERC OR NOT EXISTS "${OPENDBC_SHADERC}")
    message(FATAL_ERROR "OPENDBC_SHADERC must point to opendbc_shaderc")
endif()
if(NOT DEFINED OPENDBC_SOURCE_ROOT OR NOT DEFINED OPENDBC_SHADER_VERIFY_DIR)
    message(FATAL_ERROR "source root and verification directories are required")
endif()
if(NOT OPENDBC_SHADER_MODE MATCHES "^(verify|update)$")
    message(FATAL_ERROR "OPENDBC_SHADER_MODE must be verify or update")
endif()

file(REMOVE_RECURSE "${OPENDBC_SHADER_VERIFY_DIR}")
file(MAKE_DIRECTORY "${OPENDBC_SHADER_VERIFY_DIR}")
# Engine shaders, then the Studio's Scene view shaders, which the runner never loads.
foreach(OPENDBC_SHADER IN ITEMS shaders/dbclassic_tri shaders/dbclassic_tri_multiview
                                shaders/shadow_volume shaders/shadow_volume_multiview
                                shaders/vr_transfer shaders/vr_transfer_array shaders/vr_spacewarp
                                tools/studio/shaders/scene_mesh tools/studio/shaders/scene_line)
    get_filename_component(OPENDBC_SHADER_NAME "${OPENDBC_SHADER}" NAME)
    get_filename_component(OPENDBC_SHADER_DIR "${OPENDBC_SHADER}" DIRECTORY)
    set(OPENDBC_OUTPUTS)
    foreach(OPENDBC_OUTPUT_NAME IN ITEMS vert.spv frag.spv vert.msl frag.msl)
        list(APPEND OPENDBC_OUTPUTS "${OPENDBC_SHADER_NAME}.${OPENDBC_OUTPUT_NAME}")
    endforeach()
    # Further vertex and fragment entry points, each with the stem of its own canonical files.
    set(OPENDBC_EXTRA_VERTEX_STAGES)
    set(OPENDBC_EXTRA_FRAGMENT_STAGES)
    set(OPENDBC_SHADER_FLAGS)
    if(OPENDBC_SHADER STREQUAL "shaders/dbclassic_tri")
        set(OPENDBC_EXTRA_VERTEX_STAGES VSMesh dbclassic_mesh VSMeshSimple dbclassic_mesh_simple)
        set(OPENDBC_EXTRA_FRAGMENT_STAGES
            PSMainOpaque dbclassic_tri_opaque
            PSMainSimple dbclassic_tri_simple
            PSMainSimpleOpaque dbclassic_tri_simple_opaque)
    elseif(OPENDBC_SHADER STREQUAL "shaders/dbclassic_tri_multiview")
        set(OPENDBC_SHADER_FLAGS --multiview)
        set(OPENDBC_EXTRA_VERTEX_STAGES
            VSMesh dbclassic_mesh_multiview
            VSMeshSimple dbclassic_mesh_simple_multiview)
        set(OPENDBC_EXTRA_FRAGMENT_STAGES
            PSMainOpaque dbclassic_tri_opaque_multiview
            PSMainSimple dbclassic_tri_simple_multiview
            PSMainSimpleOpaque dbclassic_tri_simple_opaque_multiview)
    elseif(OPENDBC_SHADER STREQUAL "shaders/shadow_volume_multiview")
        set(OPENDBC_SHADER_FLAGS --multiview)
    elseif(OPENDBC_SHADER STREQUAL "shaders/vr_spacewarp")
        set(OPENDBC_SHADER_FLAGS --multiview)
        set(OPENDBC_EXTRA_VERTEX_STAGES
            VSMesh vr_spacewarp_mesh
            VSSky vr_spacewarp_sky)
    endif()
    set(OPENDBC_EXTRA_ARGUMENTS)
    while(OPENDBC_EXTRA_VERTEX_STAGES)
        list(POP_FRONT OPENDBC_EXTRA_VERTEX_STAGES OPENDBC_ENTRY OPENDBC_STEM)
        list(APPEND OPENDBC_EXTRA_ARGUMENTS --vert "${OPENDBC_ENTRY}" "${OPENDBC_SHADER_VERIFY_DIR}/${OPENDBC_STEM}")
        list(APPEND OPENDBC_OUTPUTS "${OPENDBC_STEM}.vert.spv" "${OPENDBC_STEM}.vert.msl")
    endwhile()
    while(OPENDBC_EXTRA_FRAGMENT_STAGES)
        list(POP_FRONT OPENDBC_EXTRA_FRAGMENT_STAGES OPENDBC_ENTRY OPENDBC_STEM)
        list(APPEND OPENDBC_EXTRA_ARGUMENTS --frag "${OPENDBC_ENTRY}" "${OPENDBC_SHADER_VERIFY_DIR}/${OPENDBC_STEM}")
        list(APPEND OPENDBC_OUTPUTS "${OPENDBC_STEM}.frag.spv" "${OPENDBC_STEM}.frag.msl")
    endwhile()
    execute_process(
        COMMAND "${OPENDBC_SHADERC}" ${OPENDBC_SHADER_FLAGS} "${OPENDBC_SOURCE_ROOT}/${OPENDBC_SHADER}.hlsl"
                "${OPENDBC_SHADER_VERIFY_DIR}/${OPENDBC_SHADER_NAME}" ${OPENDBC_EXTRA_ARGUMENTS}
        RESULT_VARIABLE OPENDBC_RESULT
        OUTPUT_VARIABLE OPENDBC_OUTPUT
        ERROR_VARIABLE OPENDBC_ERROR)
    if(NOT OPENDBC_RESULT EQUAL 0)
        message(FATAL_ERROR "opendbc_shaderc failed: ${OPENDBC_OUTPUT}${OPENDBC_ERROR}")
    endif()
    foreach(OPENDBC_OUTPUT_NAME IN LISTS OPENDBC_OUTPUTS)
        set(OPENDBC_EXPECTED "${OPENDBC_SOURCE_ROOT}/${OPENDBC_SHADER_DIR}/${OPENDBC_OUTPUT_NAME}")
        set(OPENDBC_GENERATED "${OPENDBC_SHADER_VERIFY_DIR}/${OPENDBC_OUTPUT_NAME}")
        if(OPENDBC_SHADER_MODE STREQUAL "update")
            file(COPY_FILE "${OPENDBC_GENERATED}" "${OPENDBC_EXPECTED}" ONLY_IF_DIFFERENT)
            continue()
        endif()
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E compare_files "${OPENDBC_EXPECTED}" "${OPENDBC_GENERATED}"
            RESULT_VARIABLE OPENDBC_COMPARE)
        if(NOT OPENDBC_COMPARE EQUAL 0)
            message(FATAL_ERROR "canonical shader is stale: ${OPENDBC_EXPECTED}")
        endif()
    endforeach()
endforeach()
if(OPENDBC_SHADER_MODE STREQUAL "update")
    message(STATUS "Canonical shaders regenerated with the pinned DXC")
else()
    message(STATUS "Canonical shaders match the pinned DXC")
endif()
