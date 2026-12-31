#include "draw_system.hpp"
#include "engine_kernel.hpp"
#include "graphics_device_system.hpp"
#include "object_manager.hpp"
#include "renderer_internal.hpp"
#include "renderer_system.hpp"
#include "sprite_system.hpp"
#include "vr_multiview.hpp"
#include "vr_spacewarp.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <unordered_set>

namespace dbc
{
    namespace
    {
        struct GpuStereoVertexUniforms
        {
            std::array<glm::mat4, 2> ViewProj{glm::mat4(1.0f), glm::mat4(1.0f)};
        };
        static_assert(sizeof(GpuStereoVertexUniforms) == 128);

        struct GpuStereoFragmentUniforms
        {
            std::array<GpuFragmentUniforms, 2> Eyes{};
        };
        static_assert(sizeof(GpuStereoFragmentUniforms) == 1536);

        struct GpuStereoMaterialUniforms
        {
            float ViewToWorld[6][4]{};
            float Params[4]{};
            float LayerHeights[4]{};
            float LayerSlope[4]{};
        };
        static_assert(sizeof(GpuStereoMaterialUniforms) == 144);

        [[nodiscard]] double StereoTicksToMilliseconds(Uint64 Ticks)
        {
            const Uint64 Frequency = SDL_GetPerformanceFrequency();
            return Frequency ? static_cast<double>(Ticks) * 1000.0 / static_cast<double>(Frequency) : 0.0;
        }

        struct StereoStepTimer
        {
            double& Target;
            Uint64 Start = SDL_GetPerformanceCounter();

            ~StereoStepTimer()
            {
                Target += StereoTicksToMilliseconds(SDL_GetPerformanceCounter() - Start);
            }
        };

        struct ActiveViewGuard
        {
            const RenderView*& Slot;
            const RenderView* Saved = nullptr;

            explicit ActiveViewGuard(const RenderView*& SlotRef) : Slot(SlotRef), Saved(SlotRef) {}

            ~ActiveViewGuard()
            {
                Slot = Saved;
            }
        };

        [[nodiscard]] GpuStereoFragmentUniforms AdjustStereoFragUbo(const GpuStereoFragmentUniforms& Base,
                                                                    const GpuStereoFragmentUniforms& Base2d, bool Is2d,
                                                                    bool Fog, bool BlackFog, bool Ambient)
        {
            GpuStereoFragmentUniforms Out = Is2d ? Base2d : Base;
            for (auto& Eye : Out.Eyes)
            {
                if (!Fog)
                {
                    Eye.Flags[1] = 0.0f;
                }
                if (BlackFog)
                {
                    Eye.FogColorDist[0] = 0.0f;
                    Eye.FogColorDist[1] = 0.0f;
                    Eye.FogColorDist[2] = 0.0f;
                }
                if (!Ambient)
                {
                    Eye.AmbientColor[3] = 0.0f;
                }
            }
            return Out;
        }

        [[nodiscard]] bool EnsureSpaceWarpBuffers(SDL_GPUDevice* Device, SDL_GPUBuffer*& VertexBuffer,
                                                  SDL_GPUTransferBuffer*& TransferBuffer, Uint32& Capacity,
                                                  Uint32 RequiredBytes)
        {
            if (RequiredBytes == 0u)
            {
                return true;
            }
            if (VertexBuffer && TransferBuffer && Capacity >= RequiredBytes)
            {
                return true;
            }
            Uint32 NextCapacity = std::max(Capacity, 65536u);
            while (NextCapacity < RequiredBytes)
            {
                if (NextCapacity > std::numeric_limits<Uint32>::max() / 2u)
                {
                    NextCapacity = RequiredBytes;
                    break;
                }
                NextCapacity *= 2u;
            }

            SDL_GPUBufferCreateInfo BufferInfo{};
            BufferInfo.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
            BufferInfo.size = NextCapacity;
            SDL_GPUBuffer* NewBuffer = SDL_CreateGPUBuffer(Device, &BufferInfo);
            if (!NewBuffer)
            {
                return false;
            }

            SDL_GPUTransferBufferCreateInfo TransferInfo{};
            TransferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            TransferInfo.size = NextCapacity;
            SDL_GPUTransferBuffer* NewTransfer = SDL_CreateGPUTransferBuffer(Device, &TransferInfo);
            if (!NewTransfer)
            {
                SDL_ReleaseGPUBuffer(Device, NewBuffer);
                return false;
            }

            if (VertexBuffer)
            {
                SDL_ReleaseGPUBuffer(Device, VertexBuffer);
            }
            if (TransferBuffer)
            {
                SDL_ReleaseGPUTransferBuffer(Device, TransferBuffer);
            }
            VertexBuffer = NewBuffer;
            TransferBuffer = NewTransfer;
            Capacity = NextCapacity;
            return true;
        }
    } // namespace

    void RendererSystem::ReleaseSpaceWarpResources()
    {
        SDL_GPUDevice* Device = Kernel_.Gpu().GpuDevice();
        if (Device)
        {
            if (SpaceWarp_.MeshCulled)
                SDL_ReleaseGPUGraphicsPipeline(Device, SpaceWarp_.MeshCulled);
            if (SpaceWarp_.MeshDoubleSided)
                SDL_ReleaseGPUGraphicsPipeline(Device, SpaceWarp_.MeshDoubleSided);
            if (SpaceWarp_.Terrain)
                SDL_ReleaseGPUGraphicsPipeline(Device, SpaceWarp_.Terrain);
            if (SpaceWarp_.Cpu)
                SDL_ReleaseGPUGraphicsPipeline(Device, SpaceWarp_.Cpu);
            if (SpaceWarp_.Sky)
                SDL_ReleaseGPUGraphicsPipeline(Device, SpaceWarp_.Sky);
            if (SpaceWarp_.VertexBuffer)
                SDL_ReleaseGPUBuffer(Device, SpaceWarp_.VertexBuffer);
            if (SpaceWarp_.TransferBuffer)
                SDL_ReleaseGPUTransferBuffer(Device, SpaceWarp_.TransferBuffer);
        }
        SpaceWarp_ = {};
    }

    bool RendererSystem::BuildPreparedStereoView(const StereoRenderView& Stereo, PreparedViewGeometry& Geometry,
                                                 RenderFrameState& Frame)
    {
        return BuildPreparedView(Stereo.ReferenceView, Geometry, Frame);
    }

    bool RendererSystem::RecordPreparedStereoView(const StereoRenderView& Stereo, const GpuStereoRenderTarget& Target,
                                                  const PreparedViewGeometry& Geometry, SDL_GPUCommandBuffer* Cmd,
                                                  RenderFrameState& Frame)
    {
        const StereoStepTimer Timer{Current_.RecordMilliseconds};
        EngineKernel& K = Kernel_;
        auto& Gpu = K.Gpu();
        if (Frame.Finalized || !Stereo.ReferenceView.Valid() || !Gpu.GpuDevice() || !Gpu.GpuSampler() || !Cmd ||
            !Target.Color || !Target.Depth || Target.Width == 0u || Target.Height == 0u ||
            Target.ColorFormat == SDL_GPU_TEXTUREFORMAT_INVALID ||
            Target.DepthFormat == SDL_GPU_TEXTUREFORMAT_INVALID || !Gpu.SupportsMultiview() ||
            Geometry.HasCustomEffects)
        {
            return false;
        }

        ActiveViewGuard ViewGuard{ActiveView_};
        ActiveView_ = &Stereo.ReferenceView;

        const auto& Vertices = Geometry.Vertices;
        const auto& Batches = Geometry.Batches;
        const bool HasReflection = Geometry.HasReflection && Gpu.SupportsStencil();
        const bool HasShadow = Geometry.HasShadow && Gpu.SupportsStencil();
        const bool NeedsDepthStore = HasShadow || HasReflection;
        SDL_GPUTexture* const DepthTexture =
            (NeedsDepthStore && Target.StorableDepth) ? Target.StorableDepth : Target.Depth;
        const bool EnableFoveation = Target.FoveationMap != nullptr || Target.RasterizationRateMap != nullptr;

        const std::array<glm::uvec2, 2> Extents{
            Target.Width ? (Stereo.EyeExtents[0].x && Stereo.EyeExtents[0].y ? Stereo.EyeExtents[0]
                                                                             : glm::uvec2{Target.Width, Target.Height})
                         : glm::uvec2{},
            Target.Width ? (Stereo.EyeExtents[1].x && Stereo.EyeExtents[1].y ? Stereo.EyeExtents[1]
                                                                             : glm::uvec2{Target.Width, Target.Height})
                         : glm::uvec2{}};
        const VrStereoViewportPlan ViewportPlan =
            BuildVrStereoViewportPlan(Extents, true, Gpu.Capabilities().MaxViewports, Stereo.EyeOrigins);

        const glm::mat4 ProjOrtho = glm::ortho(0.0f, static_cast<float>(Stereo.ReferenceView.LogicalWidth),
                                               static_cast<float>(Stereo.ReferenceView.LogicalHeight), 0.0f, 0.0f,
                                               1.0f);
        const GpuStereoVertexUniforms PerspUbo{Stereo.EyeProjection};
        const GpuStereoVertexUniforms PerspUboAdditive{Stereo.EyeAdditiveProjection};
        const GpuStereoVertexUniforms OrthoUbo{{ProjOrtho, ProjOrtho}};

        const glm::mat4 ReferenceToWorld = glm::inverse(Stereo.ReferenceView.WorldToView);
        const std::array<glm::mat4, 2> IdentityModels{glm::mat4(1.0f), glm::mat4(1.0f)};
        const std::array<glm::mat4, 2> WorldToEyeModels{Stereo.EyeWorldToView[0], Stereo.EyeWorldToView[1]};
        const std::array<glm::mat4, 2> RefToEyeModels{Stereo.EyeWorldToView[0] * ReferenceToWorld,
                                                      Stereo.EyeWorldToView[1] * ReferenceToWorld};

        // Build per-eye view-space lighting uniforms without invalidating the reference-view scene cache.
        GpuStereoFragmentUniforms FragUbo{};
        for (std::size_t Eye = 0; Eye < 2u; ++Eye)
        {
            const RenderView EyeView{Stereo.EyeWorldToView[Eye],
                                     Stereo.EyeProjection[Eye],
                                     Stereo.EyeAdditiveProjection[Eye],
                                     Stereo.ReferenceView.LogicalViewport,
                                     Stereo.ReferenceView.LogicalWidth,
                                     Stereo.ReferenceView.LogicalHeight,
                                     Extents[Eye].x,
                                     Extents[Eye].y};
            ActiveView_ = &EyeView;
            FragUbo.Eyes[Eye] = dbc::BuildFragmentUniforms(K, true);
        }
        ActiveView_ = &Stereo.ReferenceView;
        GpuStereoFragmentUniforms FragUbo2d = FragUbo;
        FragUbo2d.Eyes[0].Flags[1] = 0.0f;
        FragUbo2d.Eyes[1].Flags[1] = 0.0f;

        const auto MakeKey = [&](PipelineShader Shader, PipelineBlend Blend, PipelineStencilMode Stencil, bool CullBack,
                                 bool ClockwiseFront, bool DepthClip, bool Wireframe, bool DepthTest,
                                 bool DepthWrite) -> PipelineKey
        {
            PipelineKey Key{};
            Key.Shader = Shader;
            Key.Blend = Blend;
            Key.Stencil = Stencil;
            Key.ColorFormat = Target.ColorFormat;
            Key.DepthFormat = Target.DepthFormat;
            Key.SampleCount = Target.SampleCount;
            Key.ViewMask = VrStereoViewMask;
            Key.CullBack = CullBack;
            Key.ClockwiseFront = ClockwiseFront;
            Key.DepthClip = DepthClip;
            Key.Wireframe = Wireframe;
            Key.DepthTest = DepthTest;
            Key.DepthWrite = DepthWrite;
            Key.EnableFoveation = EnableFoveation;
            return Key;
        };

        const auto ConfigureColorStore = [&](SDL_GPUColorTargetInfo& Info, bool IsFinalPass)
        {
            if (Target.ResolveColor && IsFinalPass)
            {
                Info.resolve_texture = Target.ResolveColor;
                Info.resolve_mip_level = 0u;
                Info.resolve_layer = 0u;
                Info.cycle_resolve_texture = false;
                Info.store_op = SDL_GPU_STOREOP_RESOLVE;
            }
            else
            {
                Info.resolve_texture = nullptr;
                Info.store_op = SDL_GPU_STOREOP_STORE;
            }
        };

        SDL_GPUColorTargetInfo ColorTarget{};
        ColorTarget.texture = Target.Color;
        ColorTarget.clear_color = Geometry.ClearColor;
        ColorTarget.load_op = Geometry.OverPreviousCamera ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR;
        ColorTarget.mip_level = 0u;
        ColorTarget.layer_or_depth_plane = 0u;
        ColorTarget.cycle = false;
        ConfigureColorStore(ColorTarget, !HasReflection && !HasShadow);

        SDL_GPUDepthStencilTargetInfo DepthTarget{};
        DepthTarget.texture = DepthTexture;
        DepthTarget.clear_depth = 1.0f;
        DepthTarget.load_op = SDL_GPU_LOADOP_CLEAR;
        DepthTarget.store_op = HasShadow ? SDL_GPU_STOREOP_STORE : SDL_GPU_STOREOP_DONT_CARE;
        DepthTarget.stencil_load_op = HasReflection ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_DONT_CARE;
        DepthTarget.stencil_store_op = HasReflection ? SDL_GPU_STOREOP_STORE : SDL_GPU_STOREOP_DONT_CARE;
        DepthTarget.cycle = false;
        DepthTarget.clear_stencil = 0u;
        DepthTarget.mip_level = 0u;
        DepthTarget.layer = 0u;

        Gpu.BeginPassTiming(Cmd, "VrScene");
        SDL_GPURenderPass* Pass = BeginVrStereoRenderPass(Cmd, &ColorTarget, 1u, &DepthTarget, true,
                                                          Target.FoveationMap, Target.RasterizationRateMap);
        if (!Pass)
        {
            Gpu.CancelPassTiming(Cmd);
            return false;
        }
        ++Current_.RenderPasses;
        ApplyVrStereoViewportPlan(Pass, ViewportPlan);
        if (HasReflection)
        {
            SDL_SetGPUStencilReference(Pass, 1u);
        }

        struct StereoPassState
        {
            SDL_GPUGraphicsPipeline* Pipeline = nullptr;
            SDL_GPUBuffer* Vb0 = nullptr;
            Uint32 Vb0Offset = 0u;
            SDL_GPUBuffer* Vb1 = nullptr;
            Uint32 Vb1Offset = 0u;
            SDL_GPUBuffer* Ib = nullptr;
            Uint32 IbOffset = 0u;
            // 0 = identity (2D), 1 = WorldToEye (GPU mesh/terrain/shadow), 2 = RefToEye (CPU 3D).
            int ModelViewMode = -1;
            const GpuStereoVertexUniforms* VertexUbo = nullptr;
            bool FragUboValid = false;
            bool FragIs2d = false;
            bool FragFog = true;
            bool FragBlackFog = false;
            bool FragAmbient = true;
            bool StageUniformsValid = false;
            GpuTextureStageUniforms StageUniforms{};
            bool MaterialUniformsValid = false;
            GpuStereoMaterialUniforms MaterialUniforms{};
            Uint32 SamplerCount = 0u;
            std::array<SDL_GPUTextureSamplerBinding, 9> Samplers{};

            void ResetForNewPass()
            {
                Pipeline = nullptr;
                Vb0 = nullptr;
                Vb0Offset = 0u;
                Vb1 = nullptr;
                Vb1Offset = 0u;
                Ib = nullptr;
                IbOffset = 0u;
                ModelViewMode = -1;
                VertexUbo = nullptr;
                FragUboValid = false;
                StageUniformsValid = false;
                MaterialUniformsValid = false;
                SamplerCount = 0u;
            }
        } State;

        bool SkippedUntexturedBatches = false;
        bool PipelineFailed = false;
        SDL_GPUBuffer* const DynamicBuffer = Geometry.DynamicBuffer ? Geometry.DynamicBuffer : Gpu.GpuVertexBuffer();
        const bool HasGeometry = !Vertices.empty() || !Geometry.TerrainIndices.empty() || Geometry.MeshInstances != 0u;
        if (HasGeometry)
        {
            const auto BindPipelineCached = [&](SDL_GPUGraphicsPipeline* Pipeline)
            {
                if (Pipeline != State.Pipeline)
                {
                    State.Pipeline = Pipeline;
                    SDL_BindGPUGraphicsPipeline(Pass, Pipeline);
                    ++Current_.PipelineBinds;
                }
            };
            const auto PushVertexUboCached = [&](const GpuStereoVertexUniforms* Ubo)
            {
                if (Ubo != State.VertexUbo)
                {
                    State.VertexUbo = Ubo;
                    SDL_PushGPUVertexUniformData(Cmd, 0u, Ubo, sizeof(GpuStereoVertexUniforms));
                    ++Current_.UniformPushes;
                }
            };
            const auto PushModelViewCached = [&](int Mode)
            {
                if (Mode != State.ModelViewMode)
                {
                    State.ModelViewMode = Mode;
                    const auto& Matrices = Mode == 1 ? WorldToEyeModels : (Mode == 2 ? RefToEyeModels : IdentityModels);
                    SDL_PushGPUVertexUniformData(Cmd, 1u, Matrices.data(), sizeof(Matrices));
                    ++Current_.UniformPushes;
                }
            };
            const auto BindVb0Cached = [&](SDL_GPUBuffer* Buffer, Uint32 Offset)
            {
                if (Buffer != State.Vb0 || Offset != State.Vb0Offset)
                {
                    const SDL_GPUBufferBinding Binding{Buffer, Offset};
                    SDL_BindGPUVertexBuffers(Pass, 0u, &Binding, 1u);
                    State.Vb0 = Buffer;
                    State.Vb0Offset = Offset;
                }
            };
            const auto BindVb01Cached = [&](SDL_GPUBuffer* Buf0, Uint32 Off0, SDL_GPUBuffer* Buf1, Uint32 Off1)
            {
                const bool Need0 = Buf0 != State.Vb0 || Off0 != State.Vb0Offset;
                const bool Need1 = Buf1 != State.Vb1 || Off1 != State.Vb1Offset;
                if (Need0 && Need1)
                {
                    const SDL_GPUBufferBinding Bindings[2]{{Buf0, Off0}, {Buf1, Off1}};
                    SDL_BindGPUVertexBuffers(Pass, 0u, Bindings, 2u);
                    State.Vb0 = Buf0;
                    State.Vb0Offset = Off0;
                    State.Vb1 = Buf1;
                    State.Vb1Offset = Off1;
                }
                else if (Need0)
                {
                    BindVb0Cached(Buf0, Off0);
                }
                else if (Need1)
                {
                    const SDL_GPUBufferBinding Binding{Buf1, Off1};
                    SDL_BindGPUVertexBuffers(Pass, 1u, &Binding, 1u);
                    State.Vb1 = Buf1;
                    State.Vb1Offset = Off1;
                }
            };
            const auto BindIbCached = [&](SDL_GPUBuffer* Buffer, Uint32 Offset)
            {
                if (Buffer != State.Ib || Offset != State.IbOffset)
                {
                    const SDL_GPUBufferBinding Binding{Buffer, Offset};
                    SDL_BindGPUIndexBuffer(Pass, &Binding, SDL_GPU_INDEXELEMENTSIZE_32BIT);
                    State.Ib = Buffer;
                    State.IbOffset = Offset;
                }
            };
            const auto ResolveSampler = [&](int AddressMode, bool Filter, int SurfaceMipMode) -> SDL_GPUSampler*
            {
                const int MipMode = K.Renderer().ResolveMipmapMode(SurfaceMipMode);
                return !K.Renderer().HasMipmapModeOverride() && AddressMode == 0 && MipMode == 2
                           ? (Filter ? Gpu.GpuSampler() : Gpu.GpuSamplerNearest())
                           : Gpu.SurfaceSampler(AddressMode, Filter, MipMode);
            };

            const auto DrawBatches = [&](const GpuStereoVertexUniforms& WorldUbo, auto&& Selects,
                                         bool ForceShadowDepth = false)
            {
                for (const GpuBatch& Batch : Batches)
                {
                    if (!Selects(Batch))
                    {
                        continue;
                    }
                    const bool MaskBatch = Batch.Style.ReflectionSurface && !Batch.Style.ReflectionPass;
                    const bool ShadowOverlay = Batch.Style.ShadowOverlay;
                    const bool StencilTest = Batch.Style.ReflectionPass || Batch.Style.ReflectionOverlay;
                    const bool BatchSimple = Batch.Style.IsSimpleSingleStage();
                    const bool NoDiscard = Batch.OpaqueAlpha && !Batch.Transparent && !Batch.AlphaDepthWrite &&
                                           !Batch.Additive && Batch.MatrixGhostMode < 0 &&
                                           Batch.Style.AlphaTestThreshold <= 0.0f && Batch.Style.AlphaOverride < 0.0f;

                    SDL_GPUGraphicsPipeline* Pipeline = nullptr;
                    bool UsesSimpleFrag = false;
                    if (Batch.MeshDraw)
                    {
                        if (ForceShadowDepth)
                        {
                            continue;
                        }
                        const PipelineShader Shader =
                            BatchSimple
                                ? (NoDiscard ? PipelineShader::MeshSimpleOpaque : PipelineShader::MeshSimple)
                                : (NoDiscard ? PipelineShader::MeshOpaque : PipelineShader::MeshFull);
                        Pipeline = Gpu.GetPipeline(MakeKey(Shader, PipelineBlend::Opaque, PipelineStencilMode::None,
                                                           Batch.MeshDraw->Cull, true, true, Batch.Style.Wireframe,
                                                           true, true));
                        UsesSimpleFrag = BatchSimple;
                    }
                    else if (Batch.StaticVertices)
                    {
                        if (ForceShadowDepth)
                        {
                            Pipeline = Gpu.GetPipeline(MakeKey(PipelineShader::TerrainDepth,
                                                               PipelineBlend::ColorWriteOff, PipelineStencilMode::None,
                                                               true, false, true, false, true, true));
                            UsesSimpleFrag = false;
                        }
                        else
                        {
                            const bool TerrainSimple = BatchSimple && NoDiscard;
                            const PipelineShader Shader =
                                TerrainSimple
                                    ? PipelineShader::TerrainSimpleOpaque
                                    : (NoDiscard ? PipelineShader::TerrainOpaque : PipelineShader::TerrainFull);
                            Pipeline = Gpu.GetPipeline(MakeKey(Shader, PipelineBlend::Opaque, PipelineStencilMode::None,
                                                               true, false, true, Batch.Style.Wireframe, true, true));
                            UsesSimpleFrag = TerrainSimple;
                        }
                    }
                    else if (ForceShadowDepth)
                    {
                        Pipeline = Gpu.GetPipeline(MakeKey(PipelineShader::ShadowDepth, PipelineBlend::ColorWriteOff,
                                                           PipelineStencilMode::None, false, false, true, false, true,
                                                           true));
                        UsesSimpleFrag = false;
                    }
                    else if (MaskBatch)
                    {
                        Pipeline = Gpu.GetPipeline(MakeKey(PipelineShader::TriFull, PipelineBlend::ColorWriteOff,
                                                           PipelineStencilMode::ReflectionWrite, false, false, true,
                                                           false, true, false));
                        UsesSimpleFrag = false;
                    }
                    else if (ShadowOverlay)
                    {
                        Pipeline = Gpu.GetPipeline(MakeKey(PipelineShader::TriSimple, PipelineBlend::Alpha,
                                                           PipelineStencilMode::ShadowOverlayTest, false, false, true,
                                                           false, false, false));
                        UsesSimpleFrag = true;
                    }
                    else if (Batch.MatrixGhostMode >= 0)
                    {
                        if (Batch.MatrixGhostMode > 4)
                        {
                            continue;
                        }
                        const PipelineShader Shader = BatchSimple ? PipelineShader::TriSimple : PipelineShader::TriFull;
                        const auto Blend =
                            static_cast<PipelineBlend>(static_cast<int>(PipelineBlend::Ghost0) + Batch.MatrixGhostMode);
                        const auto Stencil =
                            StencilTest ? PipelineStencilMode::ReflectionTest : PipelineStencilMode::None;
                        Pipeline = Gpu.GetPipeline(MakeKey(Shader, Blend, Stencil, false, false, true,
                                                           Batch.Style.Wireframe, Batch.DepthTest, Batch.DepthWrite));
                        UsesSimpleFrag = BatchSimple;
                    }
                    else
                    {
                        const PipelineShader Shader =
                            BatchSimple ? (NoDiscard ? PipelineShader::TriSimpleOpaque : PipelineShader::TriSimple)
                                        : (NoDiscard ? PipelineShader::TriOpaque : PipelineShader::TriFull);
                        const PipelineBlend Blend =
                            Batch.Additive
                                ? PipelineBlend::Additive
                                : ((Batch.Transparent || Batch.AlphaDepthWrite) ? PipelineBlend::Alpha
                                                                                : PipelineBlend::Opaque);
                        const auto Stencil =
                            StencilTest ? PipelineStencilMode::ReflectionTest : PipelineStencilMode::None;
                        Pipeline = Gpu.GetPipeline(MakeKey(Shader, Blend, Stencil, false, false, true,
                                                           Batch.Style.Wireframe, Batch.DepthTest, Batch.DepthWrite));
                        UsesSimpleFrag = BatchSimple;
                    }
                    if (!Pipeline)
                    {
                        PipelineFailed = true;
                        continue;
                    }

                    const Uint32 SamplerCount = UsesSimpleFrag ? 1u : 9u;
                    SDL_GPUTexture* Stage0Texture = Batch.Texture;
                    if ((ShadowOverlay || ForceShadowDepth) && !Stage0Texture)
                    {
                        Stage0Texture = WhiteGpuTexture(K);
                    }
                    if (!Stage0Texture)
                    {
                        SkippedUntexturedBatches = true;
                        continue;
                    }

                    BindPipelineCached(Pipeline);
                    PushVertexUboCached(Batch.Is2d ? &OrthoUbo : &WorldUbo);

                    const bool FragParamsChanged = !State.FragUboValid || State.FragIs2d != Batch.Is2d ||
                                                   State.FragFog != Batch.Style.Fog ||
                                                   State.FragBlackFog != Batch.Style.BlackFog ||
                                                   State.FragAmbient != Batch.Style.Ambient;
                    if (FragParamsChanged)
                    {
                        const GpuStereoFragmentUniforms CurrentFrag =
                            AdjustStereoFragUbo(FragUbo, FragUbo2d, Batch.Is2d, Batch.Style.Fog, Batch.Style.BlackFog,
                                                Batch.Style.Ambient);
                        SDL_PushGPUFragmentUniformData(Cmd, 0u, &CurrentFrag, sizeof(CurrentFrag));
                        ++Current_.UniformPushes;
                        State.FragUboValid = true;
                        State.FragIs2d = Batch.Is2d;
                        State.FragFog = Batch.Style.Fog;
                        State.FragBlackFog = Batch.Style.BlackFog;
                        State.FragAmbient = Batch.Style.Ambient;
                    }

                    if (!UsesSimpleFrag)
                    {
                        GpuTextureStageUniforms StageUniforms{};
                        for (std::size_t Stage = 0; Stage < Batch.Style.TextureBlendModes.size(); ++Stage)
                        {
                            StageUniforms.Stages[Stage][0] = Batch.Style.TextureBlendModes[Stage];
                            StageUniforms.Stages[Stage][1] = Batch.Style.TextureCubeModes[Stage] ? 1 : 0;
                        }
                        StageUniforms.Stages[0][2] = Batch.Style.BuiltInEffect;
                        if (!State.StageUniformsValid ||
                            std::memcmp(&StageUniforms, &State.StageUniforms, sizeof(StageUniforms)) != 0)
                        {
                            SDL_PushGPUFragmentUniformData(Cmd, 1u, &StageUniforms, sizeof(StageUniforms));
                            ++Current_.UniformPushes;
                            State.StageUniforms = StageUniforms;
                            State.StageUniformsValid = true;
                        }

                        GpuStereoMaterialUniforms Material{};
                        Material.Params[2] = Batch.Style.Stage1UvScale[0];
                        Material.Params[3] = Batch.Style.Stage1UvScale[1];
                        if (Batch.Style.BuiltInEffect == 5)
                        {
                            for (int Index = 0; Index < 4; ++Index)
                            {
                                Material.LayerHeights[Index] = Batch.Style.LayerHeights[Index];
                                Material.LayerSlope[Index] = Batch.Style.LayerSlope[Index];
                            }
                            for (std::size_t Eye = 0; Eye < 2u; ++Eye)
                            {
                                const glm::vec3 Up(Stereo.EyeWorldToView[Eye][1]);
                                const std::size_t Row = Eye * 3u + 1u;
                                Material.ViewToWorld[Row][0] = Up.x;
                                Material.ViewToWorld[Row][1] = Up.y;
                                Material.ViewToWorld[Row][2] = Up.z;
                                Material.ViewToWorld[Row][3] = -glm::dot(Up, glm::vec3(Stereo.EyeWorldToView[Eye][3]));
                            }
                        }
                        if (Batch.Style.BuiltInEffect == 4)
                        {
                            for (std::size_t Eye = 0; Eye < 2u; ++Eye)
                            {
                                for (int Row = 0; Row < 3; ++Row)
                                {
                                    for (int Column = 0; Column < 3; ++Column)
                                    {
                                        Material.ViewToWorld[Eye * 3u + static_cast<std::size_t>(Row)][Column] =
                                            Stereo.EyeWorldToView[Eye][Row][Column];
                                    }
                                }
                            }
                            Material.Params[0] = Batch.AuxiliaryTextures[0] ? 1.0f : 0.0f;
                            Material.Params[1] = Batch.CubeTexture ? Batch.Style.CubeLevels : 0.0f;
                        }
                        if (!State.MaterialUniformsValid ||
                            std::memcmp(&Material, &State.MaterialUniforms, sizeof(Material)) != 0)
                        {
                            SDL_PushGPUFragmentUniformData(Cmd, 2u, &Material, sizeof(Material));
                            ++Current_.UniformPushes;
                            State.MaterialUniforms = Material;
                            State.MaterialUniformsValid = true;
                        }
                    }

                    if (SamplerCount == 1u)
                    {
                        const SDL_GPUTextureSamplerBinding Binding{
                            Stage0Texture,
                            ResolveSampler(Batch.Style.TextureAddressModes[0], Batch.Style.Filter,
                                           Batch.Style.TextureMipModes[0])};
                        if (State.SamplerCount != 1u || State.Samplers[0].texture != Binding.texture ||
                            State.Samplers[0].sampler != Binding.sampler)
                        {
                            SDL_BindGPUFragmentSamplers(Pass, 0u, &Binding, 1u);
                            ++Current_.SamplerBinds;
                            State.Samplers[0] = Binding;
                            State.SamplerCount = 1u;
                        }
                    }
                    else
                    {
                        std::array<SDL_GPUTextureSamplerBinding, 9> Bindings{};
                        SDL_GPUTexture* const WhiteTex = WhiteGpuTexture(K);
                        for (std::size_t Stage = 0; Stage < 8u; ++Stage)
                        {
                            Bindings[Stage].texture = Stage == 0u ? Stage0Texture
                                                                  : (Batch.AuxiliaryTextures[Stage - 1u]
                                                                         ? Batch.AuxiliaryTextures[Stage - 1u]
                                                                         : WhiteTex);
                            Bindings[Stage].sampler = ResolveSampler(Batch.Style.TextureAddressModes[Stage],
                                                                     Batch.Style.Filter,
                                                                     Batch.Style.TextureMipModes[Stage]);
                        }
                        Bindings[8].texture = Batch.CubeTexture ? Batch.CubeTexture : Gpu.WhiteCubeGpuTexture();
                        if (!K.Renderer().HasMipmapModeOverride())
                        {
                            Bindings[8].sampler = Batch.Style.Filter ? Gpu.GpuSampler() : Gpu.GpuSamplerNearest();
                        }
                        else
                        {
                            const int CubeMipMode = K.Renderer().ResolveMipmapMode(Batch.Style.TextureMipModes[0]);
                            Bindings[8].sampler = Gpu.SurfaceSampler(0, Batch.Style.Filter, CubeMipMode);
                        }
                        bool Same = State.SamplerCount == 9u;
                        for (std::size_t I = 0; Same && I < 9u; ++I)
                        {
                            if (State.Samplers[I].texture != Bindings[I].texture ||
                                State.Samplers[I].sampler != Bindings[I].sampler)
                            {
                                Same = false;
                            }
                        }
                        if (!Same)
                        {
                            SDL_BindGPUFragmentSamplers(Pass, 0u, Bindings.data(), 9u);
                            ++Current_.SamplerBinds;
                            State.Samplers = Bindings;
                            State.SamplerCount = 9u;
                        }
                    }

                    if (Batch.MeshDraw)
                    {
                        BindVb01Cached(Batch.StaticVertices, 0u, DynamicBuffer, Geometry.MeshInstanceOffset);
                        BindIbCached(Batch.StaticIndices, 0u);
                        PushModelViewCached(1);
                        SDL_DrawGPUIndexedPrimitives(Pass, Batch.IndexCount, Batch.InstanceCount, 0u, 0,
                                                     Batch.FirstInstance);
                        continue;
                    }
                    if (!Batch.StaticVertices)
                    {
                        // CPU 3D vertices live in ReferenceView view space; RefToEye transforms them into each eye's
                        // exact view space with full stereo IPD parallax and eye cant.
                        PushModelViewCached(Batch.Is2d ? 0 : 2);
                        BindVb0Cached(DynamicBuffer, Geometry.VertexOffset);
                        SDL_DrawGPUPrimitives(Pass, Batch.VertexCount, 1u, Batch.FirstVertex, 0u);
                        continue;
                    }
                    if (!DynamicBuffer || !TerrainInstanceBuffer_)
                    {
                        continue;
                    }
                    BindVb01Cached(Batch.StaticVertices, 0u, TerrainInstanceBuffer_, 0u);
                    BindIbCached(DynamicBuffer, Geometry.TerrainIndexByteOffset);
                    PushModelViewCached(1);
                    SDL_DrawGPUIndexedPrimitives(Pass, Batch.IndexCount, 1u,
                                                 Geometry.TerrainIndexOffset + Batch.FirstIndex, 0, 0u);
                }
            };

            const auto DrawGroup = [&](auto&& Selects)
            {
                DrawBatches(PerspUbo, [&](const GpuBatch& Batch)
                            { return Selects(Batch) && !Batch.Transparent && !Batch.Additive; });
                DrawBatches(PerspUbo, [&](const GpuBatch& Batch)
                            { return Selects(Batch) && Batch.Transparent && !Batch.Additive; });
                DrawBatches(PerspUboAdditive,
                            [&](const GpuBatch& Batch) { return Selects(Batch) && Batch.Additive; });
            };

            DrawGroup([](const GpuBatch& Batch) { return Batch.Style.Backdrop; });

            if (!Frame.HudLast && K.Sprites().SpritesDrawFirst())
            {
                DrawBatches(PerspUbo, [](const GpuBatch& Batch) { return Batch.Sprite && !Batch.Additive; });
                DrawBatches(PerspUboAdditive, [](const GpuBatch& Batch) { return Batch.Sprite && Batch.Additive; });
            }

            const auto Draw2d = [&](const GpuBatch& Batch)
            {
                return Batch.Is2d && !Batch.Style.ReflectionOverlay && !Batch.Style.ShadowOverlay &&
                       !Batch.Style.Backdrop && (!(!Frame.HudLast && K.Sprites().SpritesDrawFirst()) || !Batch.Sprite);
            };
            const auto Draw3d = [](const GpuBatch& Batch) { return !Batch.Is2d; };

            if (!HasReflection)
            {
                if (Frame.HudLast || K.Draw().IsDrawToFront())
                {
                    DrawGroup(Draw3d);
                    if (!HasShadow)
                    {
                        DrawGroup(Draw2d);
                    }
                }
                else
                {
                    DrawGroup(Draw2d);
                    DrawGroup(Draw3d);
                }
            }
            else
            {
                const auto DrawNormal3d = [](const GpuBatch& Batch)
                { return !Batch.Is2d && !Batch.Style.ReflectionSurface && !Batch.Style.ReflectionPass; };
                const auto DrawReflectionMask = [](const GpuBatch& Batch)
                { return !Batch.Is2d && Batch.Style.ReflectionSurface && !Batch.Style.ReflectionPass; };
                const auto DrawReflected = [](const GpuBatch& Batch)
                { return !Batch.Is2d && Batch.Style.ReflectionPass; };
                const auto DrawReflectionOverlay = [](const GpuBatch& Batch) { return Batch.Style.ReflectionOverlay; };

                if (!(Frame.HudLast || K.Draw().IsDrawToFront()))
                {
                    DrawGroup(Draw2d);
                }
                DrawGroup(DrawNormal3d);
                DrawGroup(DrawReflectionMask);
                SDL_EndGPURenderPass(Pass);

                ColorTarget.load_op = SDL_GPU_LOADOP_LOAD;
                ConfigureColorStore(ColorTarget, !HasShadow);
                DepthTarget.load_op = SDL_GPU_LOADOP_CLEAR;
                DepthTarget.store_op = HasShadow ? SDL_GPU_STOREOP_STORE : SDL_GPU_STOREOP_DONT_CARE;
                DepthTarget.stencil_load_op = SDL_GPU_LOADOP_LOAD;
                DepthTarget.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
                Gpu.BeginPassTiming(Cmd, "VrReflection");
                Pass = BeginVrStereoRenderPass(Cmd, &ColorTarget, 1u, &DepthTarget, true, Target.FoveationMap,
                                               Target.RasterizationRateMap);
                if (!Pass)
                {
                    Gpu.CancelPassTiming(Cmd);
                    return false;
                }
                ++Current_.RenderPasses;
                State.ResetForNewPass();
                ApplyVrStereoViewportPlan(Pass, ViewportPlan);
                SDL_SetGPUStencilReference(Pass, 1u);
                DrawGroup(DrawReflected);
                DrawGroup(DrawReflectionOverlay);
                if ((Frame.HudLast || K.Draw().IsDrawToFront()) && !HasShadow)
                {
                    DrawGroup(Draw2d);
                }
            }

            if (HasShadow)
            {
                SDL_EndGPURenderPass(Pass);
                ColorTarget.load_op = SDL_GPU_LOADOP_LOAD;
                ConfigureColorStore(ColorTarget, true);
                DepthTarget.load_op = HasReflection ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
                DepthTarget.store_op = SDL_GPU_STOREOP_DONT_CARE;
                DepthTarget.stencil_load_op = SDL_GPU_LOADOP_CLEAR;
                DepthTarget.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
                Gpu.BeginPassTiming(Cmd, "VrShadow");
                Pass = BeginVrStereoRenderPass(Cmd, &ColorTarget, 1u, &DepthTarget, true, Target.FoveationMap,
                                               Target.RasterizationRateMap);
                if (!Pass)
                {
                    Gpu.CancelPassTiming(Cmd);
                    return false;
                }
                ++Current_.RenderPasses;
                State.ResetForNewPass();
                ApplyVrStereoViewportPlan(Pass, ViewportPlan);
                SDL_SetGPUStencilReference(Pass, 0u);

                if (HasReflection)
                {
                    DrawBatches(
                        PerspUbo,
                        [](const GpuBatch& Batch)
                        { return !Batch.Is2d && !Batch.Style.ReflectionPass && Batch.DepthTest && Batch.DepthWrite; },
                        true);
                }

                SDL_GPUGraphicsPipeline* NearCapPipeline = Gpu.GetPipeline(MakeKey(
                    PipelineShader::ShadowNearCap, PipelineBlend::ColorWriteOff, PipelineStencilMode::ShadowVolumeCount,
                    false, false, false, false, true, false));
                SDL_GPUGraphicsPipeline* VolumePipeline = Gpu.GetPipeline(MakeKey(
                    PipelineShader::ShadowVolume, PipelineBlend::ColorWriteOff, PipelineStencilMode::ShadowVolumeCount,
                    false, false, false, false, true, false));
                if (NearCapPipeline && VolumePipeline)
                {
                    const auto NearCapIndices = static_cast<Uint32>(ShadowNearCapIndexCount_);
                    BindPipelineCached(NearCapPipeline);
                    PushVertexUboCached(&PerspUbo);
                    PushModelViewCached(1);
                    BindVb0Cached(ShadowVertexBuffer_, 0u);
                    BindIbCached(ShadowIndexBuffer_, 0u);
                    SDL_DrawGPUIndexedPrimitives(Pass, NearCapIndices, 1u, 0u, 0, 0u);
                    BindPipelineCached(VolumePipeline);
                    SDL_DrawGPUIndexedPrimitives(Pass, static_cast<Uint32>(ShadowVolumeIndexCount_) - NearCapIndices,
                                                 1u, NearCapIndices, 0, 0u);
                }
                for (int Shade = 1; Shade <= GlobalShadowShades_; ++Shade)
                {
                    SDL_SetGPUStencilReference(Pass, static_cast<Uint8>(Shade));
                    DrawBatches(OrthoUbo, [](const GpuBatch& Batch) { return Batch.Style.ShadowOverlay; });
                }
                SDL_SetGPUStencilReference(Pass, 0u);
                if (Frame.HudLast || K.Draw().IsDrawToFront())
                {
                    DrawGroup(Draw2d);
                }
            }
        }
        SDL_EndGPURenderPass(Pass);

        if (PipelineFailed)
        {
            return false;
        }
        if (SkippedUntexturedBatches)
        {
            ReportRenderError("batch with no texture");
        }
        Frame.HasErrors |= SkippedUntexturedBatches;
        Frame.WorldRendered |=
            (Geometry.Scene && (!Geometry.Scene->World.Triangles.empty() || !Geometry.Scene->MeshDraws.empty())) ||
            !Geometry.TerrainIndices.empty();
        const uint64_t ViewVertices =
            uint64_t{Vertices.size()} + Geometry.TerrainIndices.size() + Geometry.MeshIndices + ShadowVolumeIndexCount_;
        Frame.Vertices = static_cast<int>(
            std::min<uint64_t>(static_cast<uint64_t>(Frame.Vertices) + ViewVertices, std::numeric_limits<int>::max()));
        Frame.Batches += static_cast<int>(Batches.size()) + (ShadowVolumeIndexCount_ != 0u ? 2 : 0);
        ++Frame.Views;
        return true;
    }

    bool RendererSystem::RecordSpaceWarpPass(const StereoRenderView& Stereo, const GpuSpaceWarpTarget& Target,
                                             const PreparedViewGeometry& Geometry, VrSpaceWarpHistory& History,
                                             SDL_GPUCommandBuffer* Cmd)
    {
        auto& Gpu = Kernel_.Gpu();
        SDL_GPUDevice* Device = Gpu.GpuDevice();
        if (!Device || !Cmd || !Target.Motion || !Target.Depth || Target.Width == 0u || Target.Height == 0u ||
            Target.MotionFormat == SDL_GPU_TEXTUREFORMAT_INVALID ||
            Target.DepthFormat == SDL_GPU_TEXTUREFORMAT_INVALID || !Gpu.SupportsMultiview())
        {
            return false;
        }

        if (SpaceWarp_.MotionFormat != Target.MotionFormat || SpaceWarp_.DepthFormat != Target.DepthFormat)
        {
            ReleaseSpaceWarpResources();
            SpaceWarp_.MotionFormat = Target.MotionFormat;
            SpaceWarp_.DepthFormat = Target.DepthFormat;
        }
        if (!SpaceWarp_.MeshCulled)
        {
            SpaceWarp_.MeshCulled = Gpu.CreateSpaceWarpPipeline(SpaceWarpShaderKind::Mesh, Target.MotionFormat,
                                                                Target.DepthFormat, VrStereoViewMask, false, true);
            SpaceWarp_.MeshDoubleSided = Gpu.CreateSpaceWarpPipeline(SpaceWarpShaderKind::Mesh, Target.MotionFormat,
                                                                     Target.DepthFormat, VrStereoViewMask, true, true);
            SpaceWarp_.Terrain = Gpu.CreateSpaceWarpPipeline(SpaceWarpShaderKind::Terrain, Target.MotionFormat,
                                                             Target.DepthFormat, VrStereoViewMask, false, false);
            SpaceWarp_.Cpu = Gpu.CreateSpaceWarpPipeline(SpaceWarpShaderKind::Cpu, Target.MotionFormat,
                                                         Target.DepthFormat, VrStereoViewMask, true, false);
            SpaceWarp_.Sky = Gpu.CreateSpaceWarpPipeline(SpaceWarpShaderKind::Sky, Target.MotionFormat,
                                                         Target.DepthFormat, VrStereoViewMask, true, false);
            if (!SpaceWarp_.MeshCulled || !SpaceWarp_.MeshDoubleSided || !SpaceWarp_.Terrain || !SpaceWarp_.Cpu ||
                !SpaceWarp_.Sky)
            {
                ReleaseSpaceWarpResources();
                return false;
            }
        }

        History.BeginFrame();

        // Build per-instance current/previous matrices for GPU-resident meshes and track keys to avoid double draws.
        std::vector<GpuWarpMeshInstance> MeshInstances;
        std::unordered_set<std::uint64_t> GpuMeshKeys;
        if (Geometry.Scene && !Geometry.Scene->MeshDraws.empty())
        {
            MeshInstances.resize(Geometry.Scene->MeshDraws.size());
            GpuMeshKeys.reserve(Geometry.Scene->MeshDraws.size());
            for (std::size_t Index = 0; Index < Geometry.Scene->MeshDraws.size(); ++Index)
            {
                const GpuMeshDraw& Draw = Geometry.Scene->MeshDraws[Index];
                History.ResolveRigidMesh(Draw.SpaceWarpKey, Draw.Instance.World, MeshInstances[Index]);
                if (Draw.SpaceWarpKey != 0u)
                {
                    GpuMeshKeys.insert(Draw.SpaceWarpKey);
                }
            }
        }

        // Collect dynamic/skinned/CPU-path opaque objects (skipping any limb already drawn via GPU MeshDraws).
        std::vector<GpuWarpCpuVertex> CpuVertices;
        std::vector<Vec3> WorldScratch;
        std::vector<glm::vec3> GlmScratch;
        if (!Geometry.SceneHidden)
        {
            Kernel_.Objects().ForEachObject(
                [&](int ObjectId, const Object3D& Object)
                {
                    if (!Object.Visible || Object.Excluded || Object.Ghosted || Object.Alpha < 0.999f ||
                        Object.AlphaMapping || Object.LockToScreen || Object.ZdepthDisabled || !Object.DepthTest ||
                        !Object.DepthWrite)
                    {
                        return;
                    }
                    for (std::size_t Limb = 0; Limb < Object.Meshes.size(); ++Limb)
                    {
                        const Mesh& MeshValue = Object.Meshes[Limb];
                        if (!MeshValue.Visible || MeshValue.Excluded)
                        {
                            continue;
                        }
                        const MeshGeometry& DrawGeom = MeshValue.DrawGeometry();
                        if (DrawGeom.Indices.empty())
                        {
                            continue;
                        }
                        const std::uint64_t Key = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(ObjectId))
                                                   << 32) |
                                                  static_cast<std::uint64_t>(Limb);
                        if (GpuMeshKeys.contains(Key))
                        {
                            continue;
                        }
                        WorldMeshVertices(Object, MeshValue, WorldScratch);
                        GlmScratch.resize(WorldScratch.size());
                        for (std::size_t I = 0; I < WorldScratch.size(); ++I)
                        {
                            GlmScratch[I] = {WorldScratch[I].X, WorldScratch[I].Y, WorldScratch[I].Z};
                        }
                        History.AppendCpuMeshTriangles(Key, GlmScratch, DrawGeom.Indices, CpuVertices);
                    }
                });
        }

        const std::size_t MeshBytes = MeshInstances.size() * sizeof(GpuWarpMeshInstance);
        const std::size_t CpuBytes = CpuVertices.size() * sizeof(GpuWarpCpuVertex);
        const std::size_t TotalBytes = MeshBytes + CpuBytes;
        if (TotalBytes > std::numeric_limits<Uint32>::max())
        {
            return false;
        }
        if (TotalBytes > 0u)
        {
            if (!EnsureSpaceWarpBuffers(Device, SpaceWarp_.VertexBuffer, SpaceWarp_.TransferBuffer,
                                        SpaceWarp_.BufferCapacity, static_cast<Uint32>(TotalBytes)))
            {
                return false;
            }
            auto* Mapped = static_cast<std::byte*>(SDL_MapGPUTransferBuffer(Device, SpaceWarp_.TransferBuffer, true));
            if (!Mapped)
            {
                return false;
            }
            if (MeshBytes > 0u)
            {
                SDL_memcpy(Mapped, MeshInstances.data(), MeshBytes);
            }
            if (CpuBytes > 0u)
            {
                SDL_memcpy(Mapped + MeshBytes, CpuVertices.data(), CpuBytes);
            }
            SDL_UnmapGPUTransferBuffer(Device, SpaceWarp_.TransferBuffer);

            SDL_GPUCopyPass* Copy = SDL_BeginGPUCopyPass(Cmd);
            if (!Copy)
            {
                return false;
            }
            const SDL_GPUTransferBufferLocation Src{SpaceWarp_.TransferBuffer, 0u};
            const SDL_GPUBufferRegion Dst{SpaceWarp_.VertexBuffer, 0u, static_cast<Uint32>(TotalBytes)};
            SDL_UploadToGPUBuffer(Copy, &Src, &Dst, true);
            SDL_EndGPUCopyPass(Copy);
            ++Current_.CopyPasses;
        }

        SDL_GPUColorTargetInfo ColorTarget{};
        ColorTarget.texture = Target.Motion;
        ColorTarget.clear_color = {0.0f, 0.0f, 0.0f, 0.0f};
        ColorTarget.load_op = SDL_GPU_LOADOP_CLEAR;
        ColorTarget.store_op = SDL_GPU_STOREOP_STORE;

        SDL_GPUDepthStencilTargetInfo DepthTarget{};
        DepthTarget.texture = Target.Depth;
        DepthTarget.clear_depth = 1.0f;
        DepthTarget.load_op = SDL_GPU_LOADOP_CLEAR;
        DepthTarget.store_op = SDL_GPU_STOREOP_STORE;
        DepthTarget.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
        DepthTarget.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;

        Gpu.BeginPassTiming(Cmd, "VrSpaceWarp");
        SDL_GPURenderPass* Pass = BeginVrStereoRenderPass(Cmd, &ColorTarget, 1u, &DepthTarget, true);
        if (!Pass)
        {
            Gpu.CancelPassTiming(Cmd);
            return false;
        }
        ++Current_.RenderPasses;

        const std::array<glm::uvec2, 2> WarpExtents{glm::uvec2{Target.Width, Target.Height},
                                                    glm::uvec2{Target.Width, Target.Height}};
        const VrStereoViewportPlan Plan =
            BuildVrStereoViewportPlan(WarpExtents, true, Gpu.Capabilities().MaxViewports);
        ApplyVrStereoViewportPlan(Pass, Plan);

        GpuSpaceWarpCameras Cameras{};
        for (std::size_t Eye = 0; Eye < 2u; ++Eye)
        {
            Cameras.CurrentVP[Eye] = Stereo.EyeProjection[Eye] * Stereo.EyeWorldToView[Eye];
            Cameras.PreviousVP[Eye] = History.HasHistory() ? History.PreviousEyeVP()[Eye] : Cameras.CurrentVP[Eye];
        }
        SDL_PushGPUVertexUniformData(Cmd, 0u, &Cameras, sizeof(Cameras));
        ++Current_.UniformPushes;

        SDL_GPUGraphicsPipeline* BoundPipeline = nullptr;
        const auto BindPipeline = [&](SDL_GPUGraphicsPipeline* Pipeline)
        {
            if (Pipeline != BoundPipeline)
            {
                BoundPipeline = Pipeline;
                SDL_BindGPUGraphicsPipeline(Pass, Pipeline);
                ++Current_.PipelineBinds;
            }
        };

        // 1) GPU-resident opaque rigid meshes.
        if (!MeshInstances.empty() && SpaceWarp_.VertexBuffer)
        {
            for (const GpuBatch& Batch : Geometry.Batches)
            {
                if (!Batch.MeshDraw || Batch.Is2d || Batch.Transparent || Batch.Additive || !Batch.DepthWrite)
                {
                    continue;
                }
                BindPipeline(Batch.MeshDraw->Cull ? SpaceWarp_.MeshCulled : SpaceWarp_.MeshDoubleSided);
                const SDL_GPUBufferBinding Vbs[2]{{Batch.StaticVertices, 0u}, {SpaceWarp_.VertexBuffer, 0u}};
                SDL_BindGPUVertexBuffers(Pass, 0u, Vbs, 2u);
                const SDL_GPUBufferBinding Ib{Batch.StaticIndices, 0u};
                SDL_BindGPUIndexBuffer(Pass, &Ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
                SDL_DrawGPUIndexedPrimitives(Pass, Batch.IndexCount, Batch.InstanceCount, 0u, 0, Batch.FirstInstance);
            }
        }

        // 2) Static world-space GPU terrains.
        SDL_GPUBuffer* const DynamicBuffer = Geometry.DynamicBuffer ? Geometry.DynamicBuffer : Gpu.GpuVertexBuffer();
        if (DynamicBuffer && !Geometry.TerrainIndices.empty())
        {
            for (const GpuBatch& Batch : Geometry.Batches)
            {
                if (!Batch.StaticVertices || Batch.MeshDraw || Batch.Is2d || Batch.Transparent || Batch.Additive ||
                    !Batch.DepthWrite)
                {
                    continue;
                }
                BindPipeline(SpaceWarp_.Terrain);
                const SDL_GPUBufferBinding Vb{Batch.StaticVertices, 0u};
                SDL_BindGPUVertexBuffers(Pass, 0u, &Vb, 1u);
                const SDL_GPUBufferBinding Ib{DynamicBuffer, Geometry.TerrainIndexByteOffset};
                SDL_BindGPUIndexBuffer(Pass, &Ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
                SDL_DrawGPUIndexedPrimitives(Pass, Batch.IndexCount, 1u,
                                             Geometry.TerrainIndexOffset + Batch.FirstIndex, 0, 0u);
            }
        }

        // 3) Dynamic / skinned / CPU-path opaque objects.
        if (!CpuVertices.empty() && SpaceWarp_.VertexBuffer)
        {
            BindPipeline(SpaceWarp_.Cpu);
            const SDL_GPUBufferBinding Vb{SpaceWarp_.VertexBuffer, static_cast<Uint32>(MeshBytes)};
            SDL_BindGPUVertexBuffers(Pass, 0u, &Vb, 1u);
            SDL_DrawGPUPrimitives(Pass, static_cast<Uint32>(CpuVertices.size()), 1u, 0u, 0u);
        }

        // 4) Sky / infinite backdrop motion at Standard-Z far plane (z = 1.0).
        GpuSpaceWarpSkyUniforms SkyUniforms{};
        for (std::size_t Eye = 0; Eye < 2u; ++Eye)
        {
            SkyUniforms.SkyToPrevious[Eye] =
                History.HasHistory()
                    ? ComputeSpaceWarpSkyTransform(Stereo.EyeProjection[Eye], Stereo.EyeWorldToView[Eye],
                                                   History.PreviousEyeProjection()[Eye],
                                                   History.PreviousEyeWorldToView()[Eye])
                    : glm::mat4(1.0f);
        }
        BindPipeline(SpaceWarp_.Sky);
        SDL_PushGPUVertexUniformData(Cmd, 0u, &SkyUniforms, sizeof(SkyUniforms));
        ++Current_.UniformPushes;
        SDL_DrawGPUPrimitives(Pass, 3u, 1u, 0u, 0u);

        SDL_EndGPURenderPass(Pass);
        return true;
    }
} // namespace dbc
