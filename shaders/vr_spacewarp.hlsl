// Single-pass stereo multiview Application SpaceWarp (XR_FB_space_warp) motion vector shader.
// Outputs per-pixel NDC velocity (currClip.xyz/currClip.w - prevClip.xyz/prevClip.w, 0) into
// R16G16B16A16_FLOAT alongside Standard-Z [0, 1] depth (0 = near, 1 = far). Strictly non-bindless.

cbuffer WarpCameras : register(b0, space1)
{
    float4x4 CurrentVP[2];
    float4x4 PreviousVP[2];
};

struct WarpVaryings
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float4 CurrentClip : TEXCOORD0;
    [[vk::location(1)]] float4 PreviousClip : TEXCOORD1;
};

struct CpuWarpInput
{
    [[vk::location(0)]] float3 CurrentPos : POSITION;
    [[vk::location(1)]] float3 PreviousPos : TEXCOORD0;
};

struct MeshWarpInput
{
    [[vk::location(0)]] float3 Pos : POSITION;
    [[vk::location(1)]] float4 CurrentWorld0 : TEXCOORD0;
    [[vk::location(2)]] float4 CurrentWorld1 : TEXCOORD1;
    [[vk::location(3)]] float4 CurrentWorld2 : TEXCOORD2;
    [[vk::location(4)]] float4 PreviousWorld0 : TEXCOORD3;
    [[vk::location(5)]] float4 PreviousWorld1 : TEXCOORD4;
    [[vk::location(6)]] float4 PreviousWorld2 : TEXCOORD5;
};

// Dynamic/skinned CPU meshes (current + previous world positions) and static world-space terrains
// (the same TerrainVertex buffer bound to both location 0 and location 1).
WarpVaryings VSMain(CpuWarpInput Input, uint ViewId : SV_ViewID)
{
    WarpVaryings Output;
    Output.CurrentClip = mul(CurrentVP[ViewId], float4(Input.CurrentPos, 1.0));
    Output.PreviousClip = mul(PreviousVP[ViewId], float4(Input.PreviousPos, 1.0));
    Output.Position = Output.CurrentClip;
    return Output;
}

// Instanced GPU-resident opaque meshes using existing object-space vertex/index buffers + GpuWarpMeshInstance.
WarpVaryings VSMesh(MeshWarpInput Input, uint ViewId : SV_ViewID)
{
    const float3x4 CurrentWorld = float3x4(Input.CurrentWorld0, Input.CurrentWorld1, Input.CurrentWorld2);
    const float3x4 PreviousWorld = float3x4(Input.PreviousWorld0, Input.PreviousWorld1, Input.PreviousWorld2);
    const float3 CurrPos = mul(CurrentWorld, float4(Input.Pos, 1.0));
    const float3 PrevPos = mul(PreviousWorld, float4(Input.Pos, 1.0));
    WarpVaryings Output;
    Output.CurrentClip = mul(CurrentVP[ViewId], float4(CurrPos, 1.0));
    Output.PreviousClip = mul(PreviousVP[ViewId], float4(PrevPos, 1.0));
    Output.Position = Output.CurrentClip;
    return Output;
}

// Full-screen sky/backdrop at Standard-Z far plane (z = 1.0). Uses CurrentVP[0..1] as SkyToPrevious[0..1].
WarpVaryings VSSky(uint VertexId : SV_VertexID, uint ViewId : SV_ViewID)
{
    const float2 Xy = float2((VertexId << 1) & 2, VertexId & 2) * 2.0 - 1.0;
    WarpVaryings Output;
    Output.Position = float4(Xy, 1.0, 1.0);
    Output.CurrentClip = Output.Position;
    const float4 Prev = mul(CurrentVP[ViewId], Output.CurrentClip);
    // Pin previous NDC Z to 1.0 (far plane) so infinite sky has zero depth velocity.
    Output.PreviousClip = float4(Prev.xy, Prev.w, Prev.w);
    return Output;
}

float4 PSMain(WarpVaryings Input) : SV_Target0
{
    if (Input.PreviousClip.w <= 0.0001 || Input.CurrentClip.w <= 0.0001)
        return float4(0.0, 0.0, 0.0, 0.0);
    const float3 Delta = Input.CurrentClip.xyz / Input.CurrentClip.w - Input.PreviousClip.xyz / Input.PreviousClip.w;
    return float4(Delta, 0.0);
}
