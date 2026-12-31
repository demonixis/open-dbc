#include "vr_multiview.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace dbc
{
    namespace
    {
        [[nodiscard]] bool IsFiniteVec3(const glm::dvec3& Value)
        {
            return std::isfinite(Value.x) && std::isfinite(Value.y) && std::isfinite(Value.z);
        }

        [[nodiscard]] bool IsFiniteVec4(const glm::vec4& Value)
        {
            return std::isfinite(Value.x) && std::isfinite(Value.y) && std::isfinite(Value.z) && std::isfinite(Value.w);
        }

        // Extracts an orthonormal left-handed basis {right, up, forward} from an eye-to-world matrix.
        [[nodiscard]] bool ExtractEyeBasis(const glm::mat4& EyeToWorld, glm::dvec3& Position, glm::dmat3& Axes)
        {
            const glm::dvec3 RawForward(EyeToWorld[2].x, EyeToWorld[2].y, EyeToWorld[2].z);
            const glm::dvec3 RawUp(EyeToWorld[1].x, EyeToWorld[1].y, EyeToWorld[1].z);
            Position = glm::dvec3(EyeToWorld[3].x, EyeToWorld[3].y, EyeToWorld[3].z);
            if (!IsFiniteVec3(Position) || !IsFiniteVec3(RawForward) || !IsFiniteVec3(RawUp))
            {
                return false;
            }
            const double ForwardLength = glm::length(RawForward);
            if (!(ForwardLength > 1e-6))
            {
                return false;
            }
            const glm::dvec3 Forward = RawForward / ForwardLength;
            // Left-handed (+X right, +Y up, +Z forward): cross(up, forward) = right.
            const glm::dvec3 RawRight = glm::cross(RawUp, Forward);
            const double RightLength = glm::length(RawRight);
            if (!(RightLength > 1e-6))
            {
                return false;
            }
            const glm::dvec3 Right = RawRight / RightLength;
            const glm::dvec3 Up = glm::cross(Forward, Right);
            Axes = glm::dmat3(Right, Up, Forward);
            return true;
        }
    } // namespace

    glm::mat4 VrProjectionFromTangents(const glm::vec4& Tangents, float Near, float Far)
    {
        const float L = Tangents.x;
        const float R = Tangents.y;
        const float D = Tangents.z;
        const float U = Tangents.w;
        glm::mat4 Result(0.0f);
        Result[0][0] = 2.0f / (R - L);
        Result[1][1] = 2.0f / (U - D);
        Result[2][0] = -(R + L) / (R - L);
        Result[2][1] = -(U + D) / (U - D);
        Result[2][2] = Far / (Far - Near);
        Result[2][3] = 1.0f;
        Result[3][2] = -Far * Near / (Far - Near);
        return Result;
    }

    bool TryVrCullingView(const std::array<VrStereoEyeCamera, 2>& Eyes, VrCullingCamera& Out)
    {
        std::array<glm::dvec3, 2> EyePositions{};
        std::array<glm::dmat3, 2> EyeAxes{};
        for (std::size_t Eye = 0; Eye < 2; ++Eye)
        {
            const auto& Input = Eyes[Eye];
            if (!IsFiniteVec4(Input.Tangents) || !(Input.Tangents.y > Input.Tangents.x) ||
                !(Input.Tangents.w > Input.Tangents.z) || !std::isfinite(Input.Near) || !std::isfinite(Input.Far) ||
                !(Input.Near > 0.0f) || !(Input.Far > Input.Near))
            {
                return false;
            }
            if (!ExtractEyeBasis(Input.EyeToWorld, EyePositions[Eye], EyeAxes[Eye]))
            {
                return false;
            }
        }

        const glm::dvec3 SharedPosition = (EyePositions[0] + EyePositions[1]) * 0.5;
        const glm::dvec3 AvgForward = EyeAxes[0][2] + EyeAxes[1][2];
        const glm::dvec3 AvgUp = EyeAxes[0][1] + EyeAxes[1][1];
        const double ForwardLen = glm::length(AvgForward);
        if (!IsFiniteVec3(SharedPosition) || !(ForwardLen > 1e-6))
        {
            return false;
        }
        const glm::dvec3 SharedForward = AvgForward / ForwardLen;
        const glm::dvec3 RawRight = glm::cross(AvgUp, SharedForward);
        const double RightLen = glm::length(RawRight);
        if (!(RightLen > 1e-6))
        {
            return false;
        }
        const glm::dvec3 SharedRight = RawRight / RightLen;
        const glm::dvec3 SharedUp = glm::cross(SharedForward, SharedRight);
        const glm::dmat3 SharedAxes(SharedRight, SharedUp, SharedForward);
        const glm::dmat3 ToShared = glm::transpose(SharedAxes);

        constexpr double Inf = std::numeric_limits<double>::infinity();
        glm::dvec3 Minimum(Inf);
        glm::dvec3 Maximum(-Inf);
        for (std::size_t Eye = 0; Eye < 2; ++Eye)
        {
            const glm::dvec3 Relative = ToShared * (EyePositions[Eye] - SharedPosition);
            const glm::dmat3 RelativeAxes = ToShared * EyeAxes[Eye];
            const auto& T = Eyes[Eye].Tangents;
            const std::array<double, 2> XCorners{static_cast<double>(T.x), static_cast<double>(T.y)};
            const std::array<double, 2> YCorners{static_cast<double>(T.z), static_cast<double>(T.w)};
            const std::array<double, 2> Depths{static_cast<double>(Eyes[Eye].Near), static_cast<double>(Eyes[Eye].Far)};
            // Extreme x/z and y/z slopes of a convex frustum occur at the 8 corners: near corners include IPD
            // parallax, and far corners include eye cant.
            for (const double X : XCorners)
            {
                for (const double Y : YCorners)
                {
                    const glm::dvec3 Ray = RelativeAxes * glm::dvec3(X, Y, 1.0);
                    for (const double Depth : Depths)
                    {
                        const glm::dvec3 Corner = Relative + Depth * Ray;
                        if (!(Corner.z > 0.0))
                        {
                            return false;
                        }
                        const glm::dvec3 Bound(Corner.x / Corner.z, Corner.y / Corner.z, Corner.z);
                        Minimum = glm::min(Minimum, Bound);
                        Maximum = glm::max(Maximum, Bound);
                    }
                }
            }
        }

        // Pad outward slightly so single-precision frustum planes never over-cull either eye.
        constexpr double Epsilon = 16.0 * static_cast<double>(std::numeric_limits<float>::epsilon());
        const auto Outward = [](double Value) { return Epsilon * std::max(1.0, std::abs(Value)); };
        const glm::vec4 Limits(static_cast<float>(Minimum.x - Outward(Minimum.x)),
                               static_cast<float>(Maximum.x + Outward(Maximum.x)),
                               static_cast<float>(Minimum.y - Outward(Minimum.y)),
                               static_cast<float>(Maximum.y + Outward(Maximum.y)));
        const float SharedNear = static_cast<float>(Minimum.z * (1.0 - Epsilon));
        const float SharedFar = static_cast<float>(Maximum.z * (1.0 + Epsilon));
        if (!IsFiniteVec4(Limits) || !(Limits.y > Limits.x) || !(Limits.w > Limits.z) || !std::isfinite(SharedNear) ||
            !std::isfinite(SharedFar) || !(SharedNear > 0.0f) || !(SharedFar > SharedNear))
        {
            return false;
        }

        glm::mat4 ReferenceToWorld(1.0f);
        ReferenceToWorld[0] = glm::vec4(glm::vec3(SharedRight), 0.0f);
        ReferenceToWorld[1] = glm::vec4(glm::vec3(SharedUp), 0.0f);
        ReferenceToWorld[2] = glm::vec4(glm::vec3(SharedForward), 0.0f);
        ReferenceToWorld[3] = glm::vec4(glm::vec3(SharedPosition), 1.0f);

        // Inverse of rigid orthonormal ReferenceToWorld.
        glm::mat4 WorldToView(1.0f);
        const glm::mat3 RotationInv = glm::transpose(glm::mat3(ReferenceToWorld));
        WorldToView = glm::mat4(RotationInv);
        WorldToView[3] = glm::vec4(-(RotationInv * glm::vec3(SharedPosition)), 1.0f);

        Out.WorldToView = WorldToView;
        Out.ReferenceToWorld = ReferenceToWorld;
        Out.Projection = VrProjectionFromTangents(Limits, SharedNear, SharedFar);
        Out.Position = glm::vec3(SharedPosition);
        Out.Tangents = Limits;
        Out.Near = SharedNear;
        Out.Far = SharedFar;
        Out.EyePositions = {glm::vec3(EyePositions[0]), glm::vec3(EyePositions[1])};
        return true;
    }

    VrStereoViewportPlan BuildVrStereoViewportPlan(const std::array<glm::uvec2, 2>& Extents, bool Multiview,
                                                   Uint32 MaxViewports, const std::array<glm::uvec2, 2>& Origins)
    {
        VrStereoViewportPlan Plan{};
        for (std::size_t Eye = 0; Eye < 2u; ++Eye)
        {
            Plan.Viewports[Eye] = {static_cast<float>(Origins[Eye].x),
                                   static_cast<float>(Origins[Eye].y),
                                   static_cast<float>(Extents[Eye].x),
                                   static_cast<float>(Extents[Eye].y),
                                   0.0f,
                                   1.0f};
            Plan.Scissors[Eye] = {static_cast<int>(Origins[Eye].x), static_cast<int>(Origins[Eye].y),
                                  static_cast<int>(Extents[Eye].x), static_cast<int>(Extents[Eye].y)};
        }
        Plan.UsesMultiViewport = Multiview && MaxViewports >= 2u;
        Plan.Count = Plan.UsesMultiViewport ? 2u : 1u;
        return Plan;
    }

    void ApplyVrStereoViewportPlan(SDL_GPURenderPass* Pass, const VrStereoViewportPlan& Plan)
    {
        if (!Pass)
        {
            return;
        }
        if (Plan.UsesMultiViewport && Plan.Count > 1u)
        {
            SDL_SetGPUViewports(Pass, Plan.Viewports.data(), Plan.Count);
            SDL_SetGPUScissors(Pass, Plan.Scissors.data(), Plan.Count);
        }
        else
        {
            SDL_SetGPUViewport(Pass, &Plan.Viewports[0]);
            SDL_SetGPUScissor(Pass, &Plan.Scissors[0]);
        }
    }

    SDL_GPURenderPass* BeginVrStereoRenderPass(SDL_GPUCommandBuffer* Commands, const SDL_GPUColorTargetInfo* Colors,
                                               Uint32 ColorCount, const SDL_GPUDepthStencilTargetInfo* Depth,
                                               bool Multiview, SDL_GPUTexture* FoveationMap,
                                               SDL_GPURasterizationRateMap* RasterizationRateMap)
    {
        if (!Multiview && !FoveationMap && !RasterizationRateMap)
        {
            return SDL_BeginGPURenderPass(Commands, Colors, ColorCount, Depth);
        }
        SDL_GPURenderPassCreateInfo Info{};
        Info.color_target_infos = Colors;
        Info.num_color_targets = ColorCount;
        Info.depth_stencil_target_info = Depth;
        Info.view_mask = Multiview ? VrStereoViewMask : 0u;
        Info.foveation_map = FoveationMap;
        Info.rasterization_rate_map = RasterizationRateMap;
        return SDL_BeginGPURenderPassEx(Commands, &Info);
    }
} // namespace dbc
