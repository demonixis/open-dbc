// Single-pass stereo multiview shadow volume shader: extrusions are in world space and each view
// transforms with its own ViewProj[ViewId] and ModelView[ViewId] into the 2-layer stencil target.

cbuffer StereoVertexUniforms : register(b0, space1)
{
    float4x4 ViewProj[2];
};

cbuffer StereoModelUniforms : register(b1, space1)
{
    float4x4 ModelView[2];
};

float4 VSMain([[vk::location(0)]] float3 Position : POSITION, uint ViewId : SV_ViewID) : SV_Position
{
    return mul(ViewProj[ViewId], mul(ModelView[ViewId], float4(Position, 1.0)));
}

float4 PSMain() : SV_Target0
{
    return float4(0.0, 0.0, 0.0, 0.0);
}
