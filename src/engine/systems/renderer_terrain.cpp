#include "engine_kernel.hpp"
#include "graphics_device_system.hpp"
#include "image_store.hpp"
#include "matrix_manager.hpp"
#include "renderer_internal.hpp"
#include "terrain_mesh.hpp"

namespace dbc
{
    bool RendererSystem::DrawsTerrainOnGpu(const Matrix& Terrain) const
    {
        // Ghost, transparent and unculled surfaces keep the CPU path with its blending and ordering.
        return Terrain.IsTerrain && !Terrain.Ghost && !Terrain.Transparency && Terrain.Cull &&
               Kernel_.Gpu().TerrainPipeline(false) != nullptr;
    }

    void RendererSystem::PrepareStaticTerrains(PreparedViewGeometry& Geometry)
    {
        EngineKernel& K = Kernel_;
        Geometry.TerrainIndices.clear();
        LastStaticTerrainTriangles_ = 0;
        SDL_GPUDevice* Device = K.Gpu().GpuDevice();
        if (!Device)
            return;

        // Drop buffers of terrains that were deleted or left the GPU path.
        for (auto It = StaticTerrains_.begin(); It != StaticTerrains_.end();)
        {
            const Matrix* Terrain = K.Matrices().GetTerrain(It->first);
            if (Terrain && DrawsTerrainOnGpu(*Terrain))
            {
                ++It;
                continue;
            }
            if (It->second.Vertices)
                SDL_ReleaseGPUBuffer(Device, It->second.Vertices);
            It = StaticTerrains_.erase(It);
        }
    }

    void RendererSystem::AppendStaticTerrains(const RenderView& View, PreparedViewGeometry& Geometry, bool AfterObjects)
    {
        EngineKernel& K = Kernel_;
        SDL_GPUDevice* Device = K.Gpu().GpuDevice();
        if (!Device)
            return;
        const glm::vec3 Camera = View.CameraPosition;
        auto& Steps = TerrainSteps_;
        K.Matrices().ForEachTerrain(
            [&](int TerrainId, const Matrix& Terrain)
            {
                if (!DrawsTerrainOnGpu(Terrain) || Terrain.RenderAfterObjects != AfterObjects)
                    return;
                StaticTerrain& Entry = StaticTerrains_[TerrainId];
                if (!Entry.Vertices || Entry.Revision != Terrain.Revision)
                {
                    BuildTerrainMesh(Terrain, Entry.Mesh);
                    if (Entry.Vertices)
                        SDL_ReleaseGPUBuffer(Device, Entry.Vertices);
                    Entry.Vertices = nullptr;
                    Entry.Revision = Terrain.Revision;
                    if (Entry.Mesh.Vertices.empty() ||
                        Entry.Mesh.Vertices.size() > std::numeric_limits<Uint32>::max() / sizeof(TerrainVertex))
                        return;
                    SDL_GPUBufferCreateInfo Info{};
                    Info.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
                    Info.size = static_cast<Uint32>(Entry.Mesh.Vertices.size() * sizeof(TerrainVertex));
                    Entry.Vertices = SDL_CreateGPUBuffer(Device, &Info);
                    if (!Entry.Vertices)
                    {
                        ReportRenderError(std::string("terrain vertex buffer creation failed: ") + SDL_GetError());
                        return;
                    }
                    Entry.PendingUpload = true;
                }
                const TerrainMesh& Mesh = Entry.Mesh;

                // Visibility and grid step per block, then each block's triangles, stitched to coarser neighbours.
                Steps.assign(Mesh.Blocks.size(), 0);
                for (std::size_t Index = 0; Index < Mesh.Blocks.size(); ++Index)
                {
                    const TerrainBlock& Block = Mesh.Blocks[Index];
                    const glm::vec3 Minimum(Block.Minimum.X, Block.Minimum.Y, Block.Minimum.Z);
                    const glm::vec3 Maximum(Block.Maximum.X, Block.Maximum.Y, Block.Maximum.Z);
                    const glm::vec3 Center = (Minimum + Maximum) * 0.5f;
                    const glm::vec3 ViewCenter(View.WorldToView * glm::vec4(Center, 1.0f));
                    const bool Visible = View.ContainsSphere(ViewCenter, glm::length(Maximum - Center));
                    int Step = 1;
                    if (Mesh.Lod)
                        Step = TerrainBlockStep(glm::length(glm::clamp(Camera, Minimum, Maximum) - Camera),
                                                Mesh.BlockSize);
                    Steps[Index] = Visible ? Step : -Step;
                }
                const auto StepOf = [&](int Bx, int Bz)
                {
                    if (Bx < 0 || Bz < 0 || Bx >= Mesh.BlocksX || Bz >= Mesh.BlocksZ)
                        return 1;
                    return std::abs(Steps[static_cast<std::size_t>(Bz) * Mesh.BlocksX + Bx]);
                };
                const auto FirstIndex = static_cast<Uint32>(Geometry.TerrainIndices.size());
                for (int Bz = 0; Bz < Mesh.BlocksZ; ++Bz)
                {
                    for (int Bx = 0; Bx < Mesh.BlocksX; ++Bx)
                    {
                        const int Step = Steps[static_cast<std::size_t>(Bz) * Mesh.BlocksX + Bx];
                        if (Step < 0)
                            continue;
                        AppendTerrainBlockIndices(
                            Mesh, Mesh.Blocks[static_cast<std::size_t>(Bz) * Mesh.BlocksX + Bx], Step,
                            {StepOf(Bx, Bz - 1), StepOf(Bx, Bz + 1), StepOf(Bx - 1, Bz), StepOf(Bx + 1, Bz)},
                            Geometry.TerrainIndices);
                    }
                }
                const auto IndexCount = static_cast<Uint32>(Geometry.TerrainIndices.size()) - FirstIndex;
                if (IndexCount == 0)
                    return;

                Image* Img = Terrain.ImageId != 0 ? K.ImageStoreRef().GetImage(Terrain.ImageId) : nullptr;
                GpuBatch Batch;
                // Like CPU triangles, an untextured terrain draws with the white texture.
                Batch.Texture = Img ? dbc::ImageGpuTexture(K, *Img, false) : nullptr;
                if (!Batch.Texture)
                    Batch.Texture = WhiteGpuTexture(K);
                Batch.OpaqueAlpha = !Img || !Img->HasAlpha;
                Batch.Style.Wireframe = Terrain.Wireframe;
                Batch.Style.Fog = Terrain.Fog;
                Batch.Style.Ambient = Terrain.Ambient;
                Batch.Style.Filter = Terrain.Filter;
                Batch.Style.TextureAddressModes[0] = Terrain.TextureMode;
                Batch.Style.TextureMipModes[0] = Terrain.MipMode;
                if (Terrain.LayerImages != std::array<int, 4>{})
                {
                    bool LayersOpaque = true;
                    // Stages 0 to 3 repeat the four layers; a deleted image leaves its layer white.
                    const auto Layer = [&](std::size_t Index) -> SDL_GPUTexture*
                    {
                        Image* LayerImage = K.ImageStoreRef().GetImage(Terrain.LayerImages[Index]);
                        if (LayerImage && LayerImage->HasAlpha)
                            LayersOpaque = false;
                        SDL_GPUTexture* Texture = LayerImage ? dbc::ImageGpuTexture(K, *LayerImage, false) : nullptr;
                        return Texture ? Texture : WhiteGpuTexture(K);
                    };
                    Batch.Texture = Layer(0);
                    for (std::size_t Index = 1; Index < 4; ++Index)
                        Batch.AuxiliaryTextures[Index - 1] = Layer(Index);
                    Batch.OpaqueAlpha = LayersOpaque;
                    Batch.Style.TextureAddressModes[0] = 0;
                    Batch.Style.BuiltInEffect = 5;
                    // Each blend spreads over 5 units of height, or 8 degrees of slope, on either side.
                    constexpr float KHeightBlend = 5.0f;
                    constexpr float KSlopeBlend = 8.0f;
                    const auto Steepness = [](float Degrees)
                    { return 1.0f - std::cos(glm::radians(std::clamp(Degrees, 0.0f, 90.0f))); };
                    Batch.Style.LayerHeights = {Terrain.PosY, Terrain.LayerMidHeight, Terrain.LayerHighHeight,
                                                KHeightBlend};
                    Batch.Style.LayerSlope = {Steepness(Terrain.LayerSlope - KSlopeBlend),
                                              Steepness(Terrain.LayerSlope + KSlopeBlend), Terrain.LayerTiles, 0.0f};
                }
                Batch.StyleHash = SurfaceStyleHash(Batch.Style);
                Batch.StaticVertices = Entry.Vertices;
                Batch.FirstIndex = FirstIndex;
                Batch.IndexCount = IndexCount;
                Geometry.Batches.push_back(Batch);
                LastStaticTerrainTriangles_ += IndexCount / 3;
            });
    }

    std::size_t RendererSystem::PendingStaticTerrainBytes() const
    {
        std::size_t VertexBytes = 0;
        for (const auto& [TerrainId, Entry] : StaticTerrains_)
        {
            (void)TerrainId;
            if (Entry.PendingUpload)
                VertexBytes += Entry.Mesh.Vertices.size() * sizeof(TerrainVertex);
        }
        const bool NeedsInstance = !StaticTerrains_.empty() && !TerrainInstanceUploaded_;
        return VertexBytes + (NeedsInstance ? sizeof(GpuVertex) : 0u);
    }

    bool RendererSystem::PrepareStaticTerrainBuffers()
    {
        if (StaticTerrains_.empty())
            return true;
        SDL_GPUDevice* Device = Kernel_.Gpu().GpuDevice();
        if (!Device)
            return false;
        if (!TerrainInstanceBuffer_)
        {
            SDL_GPUBufferCreateInfo Info{};
            Info.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
            Info.size = sizeof(GpuVertex);
            TerrainInstanceBuffer_ = SDL_CreateGPUBuffer(Device, &Info);
            TerrainInstanceUploaded_ = false;
            if (!TerrainInstanceBuffer_)
            {
                ReportRenderError(std::string("terrain instance buffer creation failed: ") + SDL_GetError());
                return false;
            }
        }
        return true;
    }

    void RendererSystem::StagePendingStaticTerrains(std::byte* Mapped, std::size_t& Offset) const
    {
        for (const auto& [TerrainId, Entry] : StaticTerrains_)
        {
            (void)TerrainId;
            if (!Entry.PendingUpload)
                continue;
            const std::size_t Bytes = Entry.Mesh.Vertices.size() * sizeof(TerrainVertex);
            SDL_memcpy(Mapped + Offset, Entry.Mesh.Vertices.data(), Bytes);
            Offset += Bytes;
        }
        if (!StaticTerrains_.empty() && !TerrainInstanceUploaded_)
        {
            GpuVertex Constant{};
            FillSurfaceMaterial(Constant, SurfaceStyle{});
            SDL_memcpy(Mapped + Offset, &Constant, sizeof(Constant));
            Offset += sizeof(Constant);
        }
    }

    void RendererSystem::EncodePendingStaticTerrains(SDL_GPUCopyPass* Copy, SDL_GPUTransferBuffer* Transfer,
                                                     std::size_t& Offset)
    {
        for (auto& [TerrainId, Entry] : StaticTerrains_)
        {
            (void)TerrainId;
            if (!Entry.PendingUpload)
                continue;
            const auto Bytes = static_cast<Uint32>(Entry.Mesh.Vertices.size() * sizeof(TerrainVertex));
            const SDL_GPUTransferBufferLocation Source{Transfer, static_cast<Uint32>(Offset)};
            const SDL_GPUBufferRegion Destination{Entry.Vertices, 0, Bytes};
            SDL_UploadToGPUBuffer(Copy, &Source, &Destination, false);
            Offset += Bytes;
            Entry.PendingUpload = false;
            // The GPU now holds the grid; the blocks keep what visibility and LOD need.
            Entry.Mesh.Vertices.clear();
            Entry.Mesh.Vertices.shrink_to_fit();
        }
        if (!StaticTerrains_.empty() && !TerrainInstanceUploaded_)
        {
            const SDL_GPUTransferBufferLocation Source{Transfer, static_cast<Uint32>(Offset)};
            const SDL_GPUBufferRegion Destination{TerrainInstanceBuffer_, 0, sizeof(GpuVertex)};
            SDL_UploadToGPUBuffer(Copy, &Source, &Destination, false);
            Offset += sizeof(GpuVertex);
            TerrainInstanceUploaded_ = true;
        }
    }

    void RendererSystem::ReleaseStaticTerrains()
    {
        SDL_GPUDevice* Device = Kernel_.Gpu().GpuDevice();
        if (Device)
        {
            for (auto& [TerrainId, Entry] : StaticTerrains_)
            {
                (void)TerrainId;
                if (Entry.Vertices)
                    SDL_ReleaseGPUBuffer(Device, Entry.Vertices);
            }
            if (TerrainInstanceBuffer_)
                SDL_ReleaseGPUBuffer(Device, TerrainInstanceBuffer_);
        }
        StaticTerrains_.clear();
        TerrainInstanceBuffer_ = nullptr;
        TerrainInstanceUploaded_ = false;
    }
} // namespace dbc
