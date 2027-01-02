#version 460

// M7.8.2: alpha-masked indexed casters into virtual shadow pages; the fragment
// stage is directional_shadow_gpu_scene_mask.frag.

#define VSM_CASTER_MASKED
#include "include/vsm_caster_vertex.glsl"
