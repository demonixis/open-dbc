// Engine single-view triangle & GPU-mesh shader. Registers follow SDL_GPU's SPIR-V layout:
// vertex uniforms in space1, fragment textures and samplers in space2, fragment uniforms in space3.

#include "dbclassic_common.hlsli"

cbuffer VertexUniforms : register(b0, space1)
{
    float4x4 ViewProj;
};

// Identity for geometry already in view space; the world-to-view matrix for static world-space meshes and
// GPU-resident meshes.
cbuffer ModelUniforms : register(b1, space1)
{
    float4x4 ModelView;
};

cbuffer FragmentUniforms : register(b0, space3)
{
    EyeFragmentUniforms FragmentEye;
};

// Blinn-Phong (stages[0].z == 4), where stage 1 holds the normal map, and terrain layers (stages[0].z == 5).
cbuffer MaterialUniforms : register(b2, space3)
{
    float4 view_to_world[3];
    float4 material_params;
    float4 layer_heights;
    float4 layer_slope;
};

Varyings VSMain(VertexInput input)
{
    return TransformTriangleVertex(input, ViewProj, ModelView);
}

Varyings VSMesh(MeshInput input)
{
    return TransformMeshVertex(input, ViewProj, ModelView);
}

SimpleVaryings VSMeshSimple(MeshInput input)
{
    return TransformMeshVertexSimple(input, ViewProj, ModelView);
}

float4 PSMain(Varyings input) : SV_Target0
{
    return ShadeFullFragment(input, FragmentEye, view_to_world, material_params, layer_heights, layer_slope, true);
}

float4 PSMainOpaque(Varyings input) : SV_Target0
{
    return ShadeFullFragment(input, FragmentEye, view_to_world, material_params, layer_heights, layer_slope, false);
}

float4 PSMainSimple(SimpleVaryings input) : SV_Target0
{
    return ShadeSimpleFragment(input, FragmentEye, true);
}

float4 PSMainSimpleOpaque(SimpleVaryings input) : SV_Target0
{
    return ShadeSimpleFragment(input, FragmentEye, false);
}
