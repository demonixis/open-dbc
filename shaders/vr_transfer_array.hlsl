// Full-screen copy/unpack of one layer from a 2D-array stereo eye texture, supporting:
//  - Layered eye transfer into OpenXR swapchains with DBC gamma gain and sRGB conversion.
//  - Single-pass side-by-side / single-eye desktop mirror preview via sub-viewports.
//  - Vulkan subsampled FDM unpack (with SDL subsampled sampler/pipeline property).
//  - Metal MTLRasterizationRateMap piecewise-linear segmented unpack.

Texture2DArray Source : register(t0, space2);
SamplerState SourceSampler : register(s0, space2);

cbuffer TransferArray : register(b0, space3)
{
    float4 GainAndDestinationSrgb;   // rgb = gamma scale, w = destination is sRGB (1 or 0)
    float4 ViewportOriginAndInvSize; // xy = viewport origin (px), zw = 1 / viewport size (px)
    float4 UvMinAndSize;             // xy = uvMin, zw = uvSize
    float4 SourceSrgbLayerOpaque;    // x = source is sRGB (1 or 0), y = array layer, z = force opaque alpha, w = unused
};

float4 VSMain(uint VertexId : SV_VertexID) : SV_Position
{
    float2 Uv = float2((VertexId << 1) & 2, VertexId & 2);
    return float4(Uv.x * 2.0 - 1.0, 1.0 - Uv.y * 2.0, 0.0, 1.0);
}

float3 EncodeSrgb(float3 Value)
{
    return select(Value > 0.0031308, 1.055 * pow(max(Value, 0.0), 1.0 / 2.4) - 0.055, 12.92 * Value);
}

float3 DecodeSrgb(float3 Value)
{
    return select(Value > 0.04045, pow((Value + 0.055) / 1.055, 2.4), Value / 12.92);
}

float4 PSMain(float4 Position : SV_Position) : SV_Target0
{
    float2 LocalUv = saturate((Position.xy - ViewportOriginAndInvSize.xy) * ViewportOriginAndInvSize.zw);
    float2 Uv = UvMinAndSize.xy + LocalUv * UvMinAndSize.zw;
    float4 Sampled = Source.SampleLevel(SourceSampler, float3(Uv, SourceSrgbLayerOpaque.y), 0.0);
    float3 Value = Sampled.rgb;
    if (SourceSrgbLayerOpaque.x != 0.0)
        Value = EncodeSrgb(Value);
    Value = clamp(Value * GainAndDestinationSrgb.rgb, 0.0, 1.0);
    if (GainAndDestinationSrgb.w != 0.0)
        Value = DecodeSrgb(Value);
    return float4(Value, SourceSrgbLayerOpaque.z != 0.0 ? 1.0 : Sampled.a);
}
