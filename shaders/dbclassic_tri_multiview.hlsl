// Engine single-pass stereo multiview triangle & GPU-mesh shader.
// Shares discrete helpers from dbclassic_common.hlsli; strictly non-bindless (sets 0..3).
// Vertex uniforms: b0,space1 (ViewProj[2], 128B), b1,space1 (ModelView[2], 128B).
// Fragment uniforms: b0,space3 (Eyes[2], 1536B), b1,space3 (TextureStageUniforms, 128B),
//                    b2,space3 (StereoMaterialUniforms, 144B).

#include "dbclassic_common.hlsli"

cbuffer StereoVertexUniforms : register(b0, space1)
{
    float4x4 ViewProj[2];
};

cbuffer StereoModelUniforms : register(b1, space1)
{
    float4x4 ModelView[2];
};

cbuffer StereoFragmentUniforms : register(b0, space3)
{
    EyeFragmentUniforms Eyes[2];
};

cbuffer StereoMaterialUniforms : register(b2, space3)
{
    // Eye 0 occupies [0..2], Eye 1 occupies [3..5].
    float4 view_to_world[6];
    float4 material_params;
    float4 layer_heights;
    float4 layer_slope;
};

Varyings VSMain(VertexInput input, uint view_id : SV_ViewID)
{
    return TransformTriangleVertex(input, ViewProj[view_id], ModelView[view_id]);
}

Varyings VSMesh(MeshInput input, uint view_id : SV_ViewID)
{
    return TransformMeshVertex(input, ViewProj[view_id], ModelView[view_id]);
}

SimpleVaryings VSMeshSimple(MeshInput input, uint view_id : SV_ViewID)
{
    return TransformMeshVertexSimple(input, ViewProj[view_id], ModelView[view_id]);
}

float4 PSMain(Varyings input, uint view_id : SV_ViewID) : SV_Target0
{
    const uint base = view_id * 3u;
    float4 eye_view_to_world[3] = {view_to_world[base], view_to_world[base + 1u], view_to_world[base + 2u]};
    return ShadeFullFragment(input, Eyes[view_id], eye_view_to_world, material_params, layer_heights, layer_slope,
                             true);
}

float4 PSMainOpaque(Varyings input, uint view_id : SV_ViewID) : SV_Target0
{
    const uint base = view_id * 3u;
    float4 eye_view_to_world[3] = {view_to_world[base], view_to_world[base + 1u], view_to_world[base + 2u]};
    return ShadeFullFragment(input, Eyes[view_id], eye_view_to_world, material_params, layer_heights, layer_slope,
                             false);
}

float4 PSMainSimple(SimpleVaryings input, uint view_id : SV_ViewID) : SV_Target0
{
    return ShadeSimpleFragment(input, Eyes[view_id], true);
}

float4 PSMainSimpleOpaque(SimpleVaryings input, uint view_id : SV_ViewID) : SV_Target0
{
    return ShadeSimpleFragment(input, Eyes[view_id], false);
}
