#pragma once

#include <SDL3/SDL_gpu.h>
#include <array>
#include <cstdint>
#include <glm/glm.hpp>

namespace dbc
{
    inline constexpr Uint8 VrStereoViewMask = 0x3u;

    // Input camera parameters for one VR eye in OpenDBC coordinates (+X right, +Y up, +Z forward).
    struct VrStereoEyeCamera
    {
        glm::mat4 EyeToWorld{1.0f};
        // Tangents of the asymmetric frustum: {tan(left), tan(right), tan(down), tan(up)}.
        glm::vec4 Tangents{-1.0f, 1.0f, -1.0f, 1.0f};
        float Near = 0.05f;
        float Far = 1000.0f;
    };

    // Conservative union camera enclosing both eyes for single-pass multiview scene build, culling and LOD.
    // Individual GPU views still render with each eye's own pose and asymmetric projection.
    struct VrCullingCamera
    {
        glm::mat4 WorldToView{1.0f};
        glm::mat4 ReferenceToWorld{1.0f};
        glm::mat4 Projection{1.0f};
        glm::vec3 Position{};
        glm::vec4 Tangents{-1.0f, 1.0f, -1.0f, 1.0f};
        float Near = 0.05f;
        float Far = 1000.0f;
        std::array<glm::vec3, 2> EyePositions{};
    };

    // Per-eye viewports and scissors for stereo multiview passes (Vulkan multiViewport, Metal Vertex Amplification).
    struct VrStereoViewportPlan
    {
        std::array<SDL_GPUViewport, 2> Viewports{};
        std::array<SDL_Rect, 2> Scissors{};
        Uint32 Count = 1u;
        bool UsesMultiViewport = false;
    };

    // OpenDBC left-handed projection (+Z forward, clip depth [0, 1]) from frustum tangents {L, R, D, U}.
    [[nodiscard]] glm::mat4 VrProjectionFromTangents(const glm::vec4& Tangents, float Near, float Far);

    // Builds a conservative culling/reference camera strictly enclosing both stereo eyes (covering both near-plane
    // IPD parallax and far-plane cant). Leaves Out unchanged on invalid inputs.
    [[nodiscard]] bool TryVrCullingView(const std::array<VrStereoEyeCamera, 2>& Eyes, VrCullingCamera& Out);

    // Builds the viewport/scissor plan for a single-pass stereo render pass, degrading cleanly on 1-viewport GPUs.
    [[nodiscard]] VrStereoViewportPlan BuildVrStereoViewportPlan(const std::array<glm::uvec2, 2>& Extents,
                                                                 bool Multiview, Uint32 MaxViewports,
                                                                 const std::array<glm::uvec2, 2>& Origins = {});

    void ApplyVrStereoViewportPlan(SDL_GPURenderPass* Pass, const VrStereoViewportPlan& Plan);

    [[nodiscard]] SDL_GPURenderPass* BeginVrStereoRenderPass(
        SDL_GPUCommandBuffer* Commands, const SDL_GPUColorTargetInfo* Colors, Uint32 ColorCount,
        const SDL_GPUDepthStencilTargetInfo* Depth, bool Multiview, SDL_GPUTexture* FoveationMap = nullptr,
        SDL_GPURasterizationRateMap* RasterizationRateMap = nullptr);
} // namespace dbc
