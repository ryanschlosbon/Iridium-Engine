# GLSL -> SPIR-V compilation (target: iridium_shaders).
#
# Every *.vert/*.frag/*.comp/... under assets/shaders becomes assets/shaders/
# <name>_<stage>.spv; the runtime loads that relative path, so the output stays in
# the source tree for now. glslc writes a Make-style depfile per shader (-MD -MF),
# so editing a .glsl include rebuilds only the shaders that include it. The glob
# uses CONFIGURE_DEPENDS so added or removed shaders re-run configure.
#
# Exports to the including scope: GLSLC_COMPILER, IRIDIUM_SHADER_COMPILER,
# IRIDIUM_SHADER_SPV_FILES and the iridium_shaders target (when glslc exists).

find_program(GLSLC_COMPILER glslc
        HINTS "$ENV{VULKAN_SDK}/bin" "/usr/local/bin" "/opt/homebrew/bin"
        DOC "Path to the glslc shader compiler"
)

set(IRIDIUM_SHADER_COMPILER "unavailable")
set(IRIDIUM_SHADER_SPV_FILES)

if(NOT GLSLC_COMPILER)
    message(WARNING "glslc not found! Shaders will NOT be compiled automatically.")
    return()
endif()

message(STATUS "Found Shader Compiler: ${GLSLC_COMPILER}")

execute_process(
        COMMAND "${GLSLC_COMPILER}" --version
        OUTPUT_VARIABLE GLSLC_VERSION_OUTPUT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
)
string(REGEX MATCH "^[^\r\n]*" IRIDIUM_SHADER_COMPILER "${GLSLC_VERSION_OUTPUT}")
if(IRIDIUM_SHADER_COMPILER STREQUAL "")
    set(IRIDIUM_SHADER_COMPILER "glslc (version unavailable)")
endif()

set(IRIDIUM_SHADER_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets/shaders")
set(IRIDIUM_SHADER_DEPFILE_DIR "${CMAKE_CURRENT_BINARY_DIR}/shader-deps")
file(MAKE_DIRECTORY "${IRIDIUM_SHADER_DEPFILE_DIR}")

file(GLOB_RECURSE IRIDIUM_SHADER_SOURCES CONFIGURE_DEPENDS
        "${IRIDIUM_SHADER_SOURCE_DIR}/*.vert"
        "${IRIDIUM_SHADER_SOURCE_DIR}/*.frag"
        "${IRIDIUM_SHADER_SOURCE_DIR}/*.comp"
        "${IRIDIUM_SHADER_SOURCE_DIR}/*.geom"
        "${IRIDIUM_SHADER_SOURCE_DIR}/*.tesc"
        "${IRIDIUM_SHADER_SOURCE_DIR}/*.tese"
        "${IRIDIUM_SHADER_SOURCE_DIR}/*.mesh"
        "${IRIDIUM_SHADER_SOURCE_DIR}/*.task"
)

# iridium_compile_shader(<source> <output .spv> [glslc options...])
function(iridium_compile_shader source output)
    get_filename_component(_output_name "${output}" NAME)
    get_filename_component(_source_name "${source}" NAME)
    set(_depfile "${IRIDIUM_SHADER_DEPFILE_DIR}/${_output_name}.d")
    add_custom_command(
            OUTPUT "${output}"
            COMMAND "${GLSLC_COMPILER}" ${ARGN}
                    -I "${IRIDIUM_SHADER_SOURCE_DIR}" "${source}" -o "${output}"
                    -MD -MF "${_depfile}"
            DEPENDS "${source}"
            DEPFILE "${_depfile}"
            COMMENT "Compiling ${_source_name} -> ${_output_name}"
            VERBATIM
    )
    set_property(GLOBAL APPEND PROPERTY IRIDIUM_SHADER_SPV_FILES "${output}")
endfunction()

foreach(_shader_source IN LISTS IRIDIUM_SHADER_SOURCES)
    # "shader.vert" -> "shader_vert.spv"
    get_filename_component(_shader_name "${_shader_source}" NAME)
    string(REPLACE "." "_" _spv_base_name "${_shader_name}")
    set(_shader_options)
    if(_shader_name STREQUAL "cluster_sort.comp" OR
            _shader_name STREQUAL "cluster_sort_prepare.comp" OR
            _shader_name STREQUAL "cluster_light_bounds.comp" OR
            _shader_name STREQUAL "directional_shadow_compact.comp" OR
            _shader_name STREQUAL "spot_shadow_compact.comp" OR
            _shader_name STREQUAL "point_shadow_compact.comp" OR
            _shader_name STREQUAL "reflection_probe_capture_compact.comp")
        # Subgroup shuffles, (M7.10.9) the light-bounds subgroup reservation
        # and (M7.12) the compaction views' subgroup-reduced telemetry require
        # SPIR-V 1.3; the renderer already creates a Vulkan 1.3 device, while
        # older shaders retain their frozen target.
        list(APPEND _shader_options --target-env=vulkan1.1)
    endif()
    if(_shader_name MATCHES "\\.(mesh|task)$" OR _shader_name MATCHES "^vgeo_")
        # M8.3: mesh shaders need SPIR-V 1.4; the virtualized-geometry shaders
        # also use buffer device addresses.
        list(APPEND _shader_options --target-env=vulkan1.2)
    endif()
    if(_shader_name STREQUAL "visibility_resolve.frag")
        # M7.11b: buffer device addresses (PhysicalStorageBuffer64).
        list(APPEND _shader_options --target-env=vulkan1.2)
    endif()
    iridium_compile_shader("${_shader_source}"
            "${IRIDIUM_SHADER_SOURCE_DIR}/${_spv_base_name}.spv"
            ${_shader_options})
endforeach()

# M7.6 qualified Hi-Z compaction uses the same source contract with one
# additional read-only result binding. Keep the default shader unchanged.
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/gpu_scene_frustum_compact.comp"
        "${IRIDIUM_SHADER_SOURCE_DIR}/gpu_scene_frustum_occlusion_compact_comp.spv"
        -DIRIDIUM_GPU_SCENE_OCCLUSION=1)

# M8.5b: the indexed culler's two-pass occlusion variant (the cluster path's
# depth pyramid, a late command buffer). The default shader is unchanged.
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/gpu_scene_frustum_compact.comp"
        "${IRIDIUM_SHADER_SOURCE_DIR}/gpu_scene_frustum_twopass_compact_comp.spv"
        -DIRIDIUM_GPU_SCENE_TWO_PASS=1)

# M9c C8b: the TAA resolve that honours depth of field's defocus mark (alpha 2 +
# amount), used only when depth of field runs before TAA; the default is unchanged.
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/taa_resolve.comp"
        "${IRIDIUM_SHADER_SOURCE_DIR}/taa_resolve_defocus_comp.spv"
        -DIRIDIUM_TAA_DEFOCUS=1)

# M9c C8c: depth of field's Optimized quality: the half-resolution gather and the
# full-resolution gather that composites it; the Full gather is the default build.
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/depth_of_field_gather.comp"
        "${IRIDIUM_SHADER_SOURCE_DIR}/depth_of_field_gather_half_comp.spv"
        -DIRIDIUM_DOF_HALF=1)
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/depth_of_field_gather.comp"
        "${IRIDIUM_SHADER_SOURCE_DIR}/depth_of_field_gather_composite_comp.spv"
        -DIRIDIUM_DOF_COMPOSITE=1)

# M9c C9: the output transform with lens effects (vignette, chromatic aberration,
# grain), used only while one is active; the default output shader is unchanged.
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/output.frag"
        "${IRIDIUM_SHADER_SOURCE_DIR}/output_lens_frag.spv"
        -DIRIDIUM_LENS=1)

# M9.1: direct G-buffer and forward-opaque draws emit motion (previous
# transform in the push block); forward-opaque writes velocity.
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/canonical_material.vert"
        "${IRIDIUM_SHADER_SOURCE_DIR}/canonical_material_velocity_vert.spv"
        -DIRIDIUM_MOTION_VERTEX=1)
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/complex_opaque_material_indexed.frag"
        "${IRIDIUM_SHADER_SOURCE_DIR}/complex_opaque_material_velocity_indexed_frag.spv"
        -DIRIDIUM_WRITE_VELOCITY=1)

# M9 G5b: the selection mask's vertex stage stays unjittered (output reads
# the mask after temporal resolve).
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/canonical_material.vert"
        "${IRIDIUM_SHADER_SOURCE_DIR}/canonical_material_unjittered_vert.spv"
        -DIRIDIUM_UNJITTERED_RASTER=1)

# M7.11b: the visibility raster's alpha-clipped variant and the packed
# (quality/compact) resolve.
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/visibility.frag"
        "${IRIDIUM_SHADER_SOURCE_DIR}/visibility_masked_frag.spv"
        -DIRIDIUM_VISIBILITY_ALPHA_MASK=1)
# M8.4: the hierarchy traversal step reading node queue 1 (the globbed build
# reads queue 0).
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_traverse.comp"
        "${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_traverse_odd_comp.spv"
        --target-env=vulkan1.2 -DIRIDIUM_VGEO_QUEUE_INPUT=1)
# M8b.1: the caster selection's traversal step reading node queue 1.
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_shadow_traverse.comp"
        "${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_shadow_traverse_odd_comp.spv"
        --target-env=vulkan1.2 -DIRIDIUM_VGEO_QUEUE_INPUT=1)
# M8b gate 1: the opaque cluster casters' mesh stage (positions only).
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_shadow_raster.mesh"
        "${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_shadow_raster_opaque_mesh.spv"
        --target-env=vulkan1.2 -DIRIDIUM_VGEO_SHADOW_OPAQUE=1)
# M7.8.2d: the cluster caster selection and mesh stages for virtual shadow pages
# (ADR-0022 section 5): the same sources with the page map and page placement.
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_shadow_seed.comp"
        "${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_shadow_seed_virtual_comp.spv"
        --target-env=vulkan1.2 -DVGEO_SHADOW_VIRTUAL=1)
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_shadow_traverse.comp"
        "${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_shadow_traverse_virtual_comp.spv"
        --target-env=vulkan1.2 -DVGEO_SHADOW_VIRTUAL=1)
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_shadow_traverse.comp"
        "${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_shadow_traverse_virtual_odd_comp.spv"
        --target-env=vulkan1.2 -DVGEO_SHADOW_VIRTUAL=1 -DIRIDIUM_VGEO_QUEUE_INPUT=1)
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_shadow_raster.mesh"
        "${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_shadow_raster_virtual_mesh.spv"
        --target-env=vulkan1.2 -DVGEO_SHADOW_VIRTUAL=1)
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_shadow_raster.mesh"
        "${IRIDIUM_SHADER_SOURCE_DIR}/vgeo_shadow_raster_virtual_opaque_mesh.spv"
        --target-env=vulkan1.2 -DVGEO_SHADOW_VIRTUAL=1 -DIRIDIUM_VGEO_SHADOW_OPAQUE=1)
# M8.3: the alpha-clipped visibility stage for cluster draws (material from
# the primitive record).
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/visibility.frag"
        "${IRIDIUM_SHADER_SOURCE_DIR}/visibility_masked_vgeo_frag.spv"
        -DIRIDIUM_VISIBILITY_ALPHA_MASK=1 -DIRIDIUM_VISIBILITY_MATERIAL_FROM_PRIMITIVE=1)
iridium_compile_shader("${IRIDIUM_SHADER_SOURCE_DIR}/visibility_resolve.frag"
        "${IRIDIUM_SHADER_SOURCE_DIR}/visibility_resolve_packed_frag.spv"
        --target-env=vulkan1.2 -DIRIDIUM_PACKED_GBUFFER=1)

get_property(IRIDIUM_SHADER_SPV_FILES GLOBAL PROPERTY IRIDIUM_SHADER_SPV_FILES)
add_custom_target(iridium_shaders ALL DEPENDS ${IRIDIUM_SHADER_SPV_FILES})
