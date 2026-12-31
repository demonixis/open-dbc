#include "vr_spacewarp.hpp"

#include <cmath>
#include <cstring>
#include <glm/gtc/quaternion.hpp>

namespace dbc
{
    namespace
    {
        [[nodiscard]] bool IsFiniteMat4(const glm::mat4& Matrix)
        {
            for (int Column = 0; Column < 4; ++Column)
            {
                for (int Row = 0; Row < 4; ++Row)
                {
                    if (!std::isfinite(Matrix[Column][Row]))
                    {
                        return false;
                    }
                }
            }
            return true;
        }

        // Extracts an orthonormal rotation matrix + translation from a rigid transform matrix.
        [[nodiscard]] bool ExtractRigidTransform(const glm::mat4& Transform, glm::dmat3& Rotation,
                                                 glm::dvec3& Translation)
        {
            if (!IsFiniteMat4(Transform))
            {
                return false;
            }
            Translation = glm::dvec3(Transform[3].x, Transform[3].y, Transform[3].z);
            const glm::dvec3 RawForward(Transform[2].x, Transform[2].y, Transform[2].z);
            const glm::dvec3 RawUp(Transform[1].x, Transform[1].y, Transform[1].z);
            const double ForwardLen = glm::length(RawForward);
            if (!(ForwardLen > 1e-6))
            {
                return false;
            }
            const glm::dvec3 Forward = RawForward / ForwardLen;
            const glm::dvec3 RawRight = glm::cross(RawUp, Forward);
            const double RightLen = glm::length(RawRight);
            if (!(RightLen > 1e-6))
            {
                return false;
            }
            const glm::dvec3 Right = RawRight / RightLen;
            const glm::dvec3 Up = glm::cross(Forward, Right);
            Rotation = glm::dmat3(Right, Up, Forward);
            return true;
        }
    } // namespace

    VrSpaceWarpDeltaPose ComputeSpaceWarpDelta(const glm::mat4& PreviousOriginToWorld,
                                               const glm::mat4& CurrentOriginToWorld)
    {
        VrSpaceWarpDeltaPose Identity{};
        glm::dmat3 PrevRot(1.0);
        glm::dvec3 PrevPos(0.0);
        glm::dmat3 CurrRot(1.0);
        glm::dvec3 CurrPos(0.0);
        if (!ExtractRigidTransform(PreviousOriginToWorld, PrevRot, PrevPos) ||
            !ExtractRigidTransform(CurrentOriginToWorld, CurrRot, CurrPos))
        {
            return Identity;
        }

        // Express the current tracking origin in the previous tracking origin's OpenDBC LH (+Z forward) axes,
        // then conjugate by Basis = diag(1, 1, -1) to convert into OpenXR RH (-Z forward) coordinates.
        const glm::dmat3 InvPrevRot = glm::transpose(PrevRot);
        const glm::dvec3 DeltaLocalLh = InvPrevRot * (CurrPos - PrevPos);
        const glm::dmat3 DeltaRotLh = InvPrevRot * CurrRot;

        const glm::dmat3 Basis(1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, -1.0);
        const glm::dmat3 DeltaRotXr = Basis * DeltaRotLh * Basis;
        const glm::dquat Quat = glm::normalize(glm::quat_cast(DeltaRotXr));
        if (!std::isfinite(Quat.x) || !std::isfinite(Quat.y) || !std::isfinite(Quat.z) || !std::isfinite(Quat.w))
        {
            return Identity;
        }

        VrSpaceWarpDeltaPose Result;
        Result.Orientation = glm::vec4(static_cast<float>(Quat.x), static_cast<float>(Quat.y),
                                       static_cast<float>(Quat.z), static_cast<float>(Quat.w));
        Result.Position = glm::vec3(static_cast<float>(DeltaLocalLh.x), static_cast<float>(DeltaLocalLh.y),
                                    static_cast<float>(-DeltaLocalLh.z));
        return Result;
    }

    glm::mat4 ComputeSpaceWarpSkyTransform(const glm::mat4& CurrentProjection, const glm::mat4& CurrentWorldToView,
                                           const glm::mat4& PreviousProjection, const glm::mat4& PreviousWorldToView)
    {
        // Strip camera translation so an infinitely distant sky rotates with the eye without parallax.
        const glm::mat4 CurrRot{glm::mat3(CurrentWorldToView)};
        const glm::mat4 PrevRot{glm::mat3(PreviousWorldToView)};
        const glm::mat4 CurrSkyVP = CurrentProjection * CurrRot;
        const glm::mat4 PrevSkyVP = PreviousProjection * PrevRot;
        const float Det = glm::determinant(CurrSkyVP);
        if (!std::isfinite(Det) || std::abs(Det) < 1e-12f)
        {
            return glm::mat4(1.0f);
        }
        const glm::mat4 Result = PrevSkyVP * glm::inverse(CurrSkyVP);
        return IsFiniteMat4(Result) ? Result : glm::mat4(1.0f);
    }

    void PackWarpWorldRows(const glm::mat4& World, float OutRows[3][4])
    {
        for (int Row = 0; Row < 3; ++Row)
        {
            for (int Column = 0; Column < 4; ++Column)
            {
                OutRows[Row][Column] = World[Column][Row];
            }
        }
    }

    void VrSpaceWarpHistory::Invalidate()
    {
        Valid_ = false;
        RigidMeshes_.clear();
        NextRigidMeshes_.clear();
        CpuMeshes_.clear();
    }

    void VrSpaceWarpHistory::BeginFrame()
    {
        ++FrameIndex_;
        NextRigidMeshes_.clear();
    }

    void VrSpaceWarpHistory::ResolveRigidMesh(std::uint64_t SpaceWarpKey, const float CurrentRows[3][4],
                                              GpuWarpMeshInstance& OutInstance)
    {
        std::memcpy(OutInstance.CurrentWorld, CurrentRows, sizeof(OutInstance.CurrentWorld));
        if (Valid_ && SpaceWarpKey != 0u)
        {
            if (const auto It = RigidMeshes_.find(SpaceWarpKey); It != RigidMeshes_.end())
            {
                std::memcpy(OutInstance.PreviousWorld, It->second.Rows, sizeof(OutInstance.PreviousWorld));
            }
            else
            {
                std::memcpy(OutInstance.PreviousWorld, CurrentRows, sizeof(OutInstance.PreviousWorld));
            }
        }
        else
        {
            std::memcpy(OutInstance.PreviousWorld, CurrentRows, sizeof(OutInstance.PreviousWorld));
        }
        if (SpaceWarpKey != 0u)
        {
            RigidEntry Next{};
            std::memcpy(Next.Rows, CurrentRows, sizeof(Next.Rows));
            Next.FrameSeen = FrameIndex_;
            NextRigidMeshes_[SpaceWarpKey] = Next;
        }
    }

    void VrSpaceWarpHistory::AppendCpuMeshTriangles(std::uint64_t MeshKey,
                                                    std::span<const glm::vec3> CurrentWorldPositions,
                                                    std::span<const std::uint32_t> Indices,
                                                    std::vector<GpuWarpCpuVertex>& OutVertices)
    {
        const std::size_t VertexCount = CurrentWorldPositions.size();
        const std::size_t TriangleIndices = (Indices.size() / 3u) * 3u;
        if (VertexCount == 0u || TriangleIndices == 0u)
        {
            return;
        }

        const std::vector<glm::vec3>* PrevPositions = nullptr;
        if (Valid_ && MeshKey != 0u)
        {
            if (const auto It = CpuMeshes_.find(MeshKey);
                It != CpuMeshes_.end() && It->second.Positions.size() == VertexCount)
            {
                PrevPositions = &It->second.Positions;
            }
        }

        OutVertices.reserve(OutVertices.size() + TriangleIndices);
        for (std::size_t Index = 0; Index + 2u < TriangleIndices; Index += 3u)
        {
            const std::uint32_t I0 = Indices[Index];
            const std::uint32_t I1 = Indices[Index + 1u];
            const std::uint32_t I2 = Indices[Index + 2u];
            if (I0 >= VertexCount || I1 >= VertexCount || I2 >= VertexCount)
            {
                continue;
            }
            const std::array<std::uint32_t, 3> CornerIndices{I0, I1, I2};
            for (const std::uint32_t Corner : CornerIndices)
            {
                const glm::vec3& Curr = CurrentWorldPositions[Corner];
                const glm::vec3& Prev = PrevPositions ? (*PrevPositions)[Corner] : Curr;
                OutVertices.push_back(GpuWarpCpuVertex{{Curr.x, Curr.y, Curr.z}, {Prev.x, Prev.y, Prev.z}});
            }
        }

        if (MeshKey != 0u)
        {
            CpuVertexEntry& Stored = CpuMeshes_[MeshKey];
            Stored.Positions.assign(CurrentWorldPositions.begin(), CurrentWorldPositions.end());
            Stored.FrameSeen = FrameIndex_;
        }
    }

    void VrSpaceWarpHistory::CommitFrame(const std::array<glm::mat4, 2>& CurrentEyeProjection,
                                         const std::array<glm::mat4, 2>& CurrentEyeWorldToView,
                                         const glm::mat4& CurrentOriginToWorld)
    {
        PreviousEyeProjection_ = CurrentEyeProjection;
        PreviousEyeWorldToView_ = CurrentEyeWorldToView;
        PreviousEyeVP_[0] = CurrentEyeProjection[0] * CurrentEyeWorldToView[0];
        PreviousEyeVP_[1] = CurrentEyeProjection[1] * CurrentEyeWorldToView[1];
        PreviousOriginToWorld_ = CurrentOriginToWorld;

        RigidMeshes_.swap(NextRigidMeshes_);
        NextRigidMeshes_.clear();

        const std::uint64_t CurrentFrame = FrameIndex_;
        std::erase_if(CpuMeshes_, [CurrentFrame](const auto& Pair) { return Pair.second.FrameSeen != CurrentFrame; });
        Valid_ = true;
    }
} // namespace dbc
