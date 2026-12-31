#pragma once

#include <SDL3/SDL_gpu.h>
#include <array>
#include <cstdint>
#include <glm/glm.hpp>
#include <span>
#include <unordered_map>
#include <vector>

namespace dbc
{
    // Relative reference-space locomotion delta in OpenXR right-handed (-Z forward) coordinates,
    // matching XrCompositionLayerSpaceWarpInfoFB::appSpaceDeltaPose.
    struct VrSpaceWarpDeltaPose
    {
        glm::vec4 Orientation{0.0f, 0.0f, 0.0f, 1.0f}; // x, y, z, w
        glm::vec3 Position{0.0f, 0.0f, 0.0f};
    };

    // Vertex uniform buffer for vr_spacewarp.hlsl (b0, space1).
    struct GpuSpaceWarpCameras
    {
        std::array<glm::mat4, 2> CurrentVP{glm::mat4(1.0f), glm::mat4(1.0f)};
        std::array<glm::mat4, 2> PreviousVP{glm::mat4(1.0f), glm::mat4(1.0f)};
    };
    static_assert(sizeof(GpuSpaceWarpCameras) == 256);

    // Vertex uniform buffer for vr_spacewarp.hlsl::VSSky (b0, space1). Padded to match WarpCameras (256 bytes).
    struct GpuSpaceWarpSkyUniforms
    {
        std::array<glm::mat4, 2> SkyToPrevious{glm::mat4(1.0f), glm::mat4(1.0f)};
        std::array<glm::mat4, 2> Reserved{glm::mat4(0.0f), glm::mat4(0.0f)};
    };
    static_assert(sizeof(GpuSpaceWarpSkyUniforms) == 256);

    // Per-instance current and previous 3x4 world matrices for instanced GPU-resident meshes (slot 1, 96 bytes).
    struct GpuWarpMeshInstance
    {
        float CurrentWorld[3][4]{};
        float PreviousWorld[3][4]{};
    };
    static_assert(sizeof(GpuWarpMeshInstance) == 96);

    // Current and previous world-space vertex positions for dynamic/skinned/CPU-path opaque meshes (24 bytes).
    struct GpuWarpCpuVertex
    {
        float CurrentPos[3]{};
        float PreviousPos[3]{};
    };
    static_assert(sizeof(GpuWarpCpuVertex) == 24);

    // Converts the change in OpenDBC tracking-origin-to-world transform (LH +Z forward) into the
    // OpenXR reference-space delta pose (RH -Z forward) required by XR_FB_space_warp.
    [[nodiscard]] VrSpaceWarpDeltaPose ComputeSpaceWarpDelta(const glm::mat4& PreviousOriginToWorld,
                                                             const glm::mat4& CurrentOriginToWorld);

    // Computes rotation-only current-far-plane-clip -> previous-clip transform for Standard-Z sky motion.
    [[nodiscard]] glm::mat4 ComputeSpaceWarpSkyTransform(const glm::mat4& CurrentProjection,
                                                         const glm::mat4& CurrentWorldToView,
                                                         const glm::mat4& PreviousProjection,
                                                         const glm::mat4& PreviousWorldToView);

    // Packs a column-major glm::mat4 into row-major 3x4 floats matching GpuMeshInstance / vr_spacewarp.hlsl.
    void PackWarpWorldRows(const glm::mat4& World, float OutRows[3][4]);

    // Tracks previous-frame eye view-projections, locomotion origin, rigid mesh world matrices and
    // dynamic CPU-mesh world vertices so Application SpaceWarp can generate accurate NDC motion vectors.
    class VrSpaceWarpHistory
    {
      public:
        void Invalidate();

        [[nodiscard]] bool HasHistory() const
        {
            return Valid_;
        }

        [[nodiscard]] const std::array<glm::mat4, 2>& PreviousEyeVP() const
        {
            return PreviousEyeVP_;
        }

        [[nodiscard]] const std::array<glm::mat4, 2>& PreviousEyeProjection() const
        {
            return PreviousEyeProjection_;
        }

        [[nodiscard]] const std::array<glm::mat4, 2>& PreviousEyeWorldToView() const
        {
            return PreviousEyeWorldToView_;
        }

        [[nodiscard]] const glm::mat4& PreviousOriginToWorld() const
        {
            return PreviousOriginToWorld_;
        }

        // Starts a new frame's motion history tracking.
        void BeginFrame();

        // Looks up previous world rows for a rigid GPU mesh keyed by SpaceWarpKey, falling back to CurrentRows
        // when the object is newly visible or history is invalid. Records CurrentRows for next frame.
        void ResolveRigidMesh(std::uint64_t SpaceWarpKey, const float CurrentRows[3][4],
                              GpuWarpMeshInstance& OutInstance);

        // Appends one dynamic/skinned CPU triangle mesh's world positions, pairing them with the previous frame's
        // cached positions when the vertex count matches (or CurrentPositions on first appearance).
        void AppendCpuMeshTriangles(std::uint64_t MeshKey, std::span<const glm::vec3> CurrentWorldPositions,
                                    std::span<const std::uint32_t> Indices,
                                    std::vector<GpuWarpCpuVertex>& OutVertices);

        // Commits camera state and sweeps entries not seen in this frame.
        void CommitFrame(const std::array<glm::mat4, 2>& CurrentEyeProjection,
                         const std::array<glm::mat4, 2>& CurrentEyeWorldToView, const glm::mat4& CurrentOriginToWorld);

      private:
        struct RigidEntry
        {
            float Rows[3][4]{};
            std::uint64_t FrameSeen = 0;
        };

        struct CpuVertexEntry
        {
            std::vector<glm::vec3> Positions;
            std::uint64_t FrameSeen = 0;
        };

        bool Valid_ = false;
        std::uint64_t FrameIndex_ = 0;
        std::array<glm::mat4, 2> PreviousEyeProjection_{glm::mat4(1.0f), glm::mat4(1.0f)};
        std::array<glm::mat4, 2> PreviousEyeWorldToView_{glm::mat4(1.0f), glm::mat4(1.0f)};
        std::array<glm::mat4, 2> PreviousEyeVP_{glm::mat4(1.0f), glm::mat4(1.0f)};
        glm::mat4 PreviousOriginToWorld_{1.0f};
        std::unordered_map<std::uint64_t, RigidEntry> RigidMeshes_;
        std::unordered_map<std::uint64_t, CpuVertexEntry> CpuMeshes_;
        std::unordered_map<std::uint64_t, RigidEntry> NextRigidMeshes_;
    };
} // namespace dbc
