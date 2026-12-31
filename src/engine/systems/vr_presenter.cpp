#include "vr_presenter.hpp"
#include "core_system.hpp"
#include "engine_kernel.hpp"
#include "gpu_command_buffer.hpp"
#include "graphics_device_system.hpp"
#include "log.hpp"
#include "renderer_system.hpp"
#include <algorithm>
#include <limits>
#include <utility>

namespace dbc
{
    namespace
    {
        bool Srgb(SDL_GPUTextureFormat Format)
        {
            return Format == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB ||
                   Format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB;
        }

        struct TransferArrayUniforms
        {
            float GainAndDestinationSrgb[4]{};
            float ViewportOriginAndInvSize[4]{};
            float UvMinAndSize[4]{};
            float SourceSrgbLayerOpaque[4]{};
        };
        static_assert(sizeof(TransferArrayUniforms) == 64);

        void DrawRrmSegments(SDL_GPUCommandBuffer* Commands, SDL_GPURenderPass* Pass,
                             const VrRrmLayerUnpackPlan& Plan, Uint32 SourceWidth, Uint32 SourceHeight,
                             const glm::vec4& DestRect, Uint32 SourceLayer, SDL_GPUTextureFormat SourceFormat,
                             SDL_GPUTextureFormat DestinationFormat, const std::array<float, 3>& Scale,
                             bool ForceOpaque)
        {
            const float InvSrcW = 1.0f / static_cast<float>(std::max(SourceWidth, 1u));
            const float InvSrcH = 1.0f / static_cast<float>(std::max(SourceHeight, 1u));
            const float ScaleX = DestRect.z * InvSrcW;
            const float ScaleY = DestRect.w * InvSrcH;
            const float DstSrgb = Srgb(DestinationFormat) ? 1.0f : 0.0f;
            const float SrcSrgb = Srgb(SourceFormat) ? 1.0f : 0.0f;
            const float OpaqueFlag = ForceOpaque ? 1.0f : 0.0f;

            for (const VrRrmAxisSegment& YSeg : Plan.YSegments)
            {
                const float DstY0 = DestRect.y + static_cast<float>(YSeg.ScreenStart) * ScaleY;
                const float DstY1 = DestRect.y + static_cast<float>(YSeg.ScreenEnd) * ScaleY;
                const float SegH = DstY1 - DstY0;
                if (!(SegH > 0.0f))
                {
                    continue;
                }
                for (const VrRrmAxisSegment& XSeg : Plan.XSegments)
                {
                    const float DstX0 = DestRect.x + static_cast<float>(XSeg.ScreenStart) * ScaleX;
                    const float DstX1 = DestRect.x + static_cast<float>(XSeg.ScreenEnd) * ScaleX;
                    const float SegW = DstX1 - DstX0;
                    if (!(SegW > 0.0f))
                    {
                        continue;
                    }
                    const SDL_GPUViewport Viewport{DstX0, DstY0, SegW, SegH, 0.0f, 1.0f};
                    const int ScX0 = static_cast<int>(std::floor(DstX0));
                    const int ScY0 = static_cast<int>(std::floor(DstY0));
                    const int ScX1 = static_cast<int>(std::ceil(DstX1));
                    const int ScY1 = static_cast<int>(std::ceil(DstY1));
                    const SDL_Rect Scissor{ScX0, ScY0, std::max(1, ScX1 - ScX0), std::max(1, ScY1 - ScY0)};
                    SDL_SetGPUViewport(Pass, &Viewport);
                    SDL_SetGPUScissor(Pass, &Scissor);

                    const TransferArrayUniforms Params{
                        {Scale[0], Scale[1], Scale[2], DstSrgb},
                        {DstX0, DstY0, 1.0f / SegW, 1.0f / SegH},
                        {XSeg.PhysicalStart * InvSrcW, YSeg.PhysicalStart * InvSrcH,
                         (XSeg.PhysicalEnd - XSeg.PhysicalStart) * InvSrcW,
                         (YSeg.PhysicalEnd - YSeg.PhysicalStart) * InvSrcH},
                        {SrcSrgb, static_cast<float>(SourceLayer), OpaqueFlag, 0.0f}};
                    SDL_PushGPUFragmentUniformData(Commands, 0u, &Params, sizeof(Params));
                    SDL_DrawGPUPrimitives(Pass, 3u, 1u, 0u, 0u);
                }
            }
        }
    } // namespace

    VrPresenter::~VrPresenter()
    {
        Reset();
    }

    void VrPresenter::Reset()
    {
        auto* Device = Kernel_.Gpu().GpuDevice();
        const auto Release = [&](Texture& Value)
        {
            if (Device && Value.Handle)
                SDL_ReleaseGPUTexture(Device, Value.Handle);
            Value = {};
        };
        for (auto& Value : Depth_)
            Release(Value);
        for (auto& Value : Color_)
            Release(Value);
        Release(LayeredDepth_);
        Release(LayeredStorableDepth_);
        Release(LayeredColor_);
        Release(LayeredMsaaColor_);
        Release(LayeredPreviewSource_);
        Release(Preview_);
        Release(PendingPreview_);
        if (Device && ClampLinearSampler_)
        {
            SDL_ReleaseGPUSampler(Device, ClampLinearSampler_);
        }
        ClampLinearSampler_ = nullptr;
        for (auto [Format, PipelineHandle] : Pipelines_)
        {
            if (Device)
                SDL_ReleaseGPUGraphicsPipeline(Device, PipelineHandle);
        }
        Pipelines_.clear();
        for (auto [Key, PipelineHandle] : ArrayPipelines_)
        {
            if (Device)
                SDL_ReleaseGPUGraphicsPipeline(Device, PipelineHandle);
        }
        ArrayPipelines_.clear();
        Eyes_ = {};
        LayeredEye_ = {};
        LayeredIntermediate_ = false;
        LayeredCopySource_ = true;
        LayeredSubsampled_ = false;
        LayeredSamples_ = SDL_GPU_SAMPLECOUNT_1;
        PreviewUpdated_ = false;
    }

    bool VrPresenter::Ensure(Texture& Target, Uint32 Width, Uint32 Height, SDL_GPUTextureFormat Format, bool Depth)
    {
        if (!Width || !Height)
            return false;
        if (Target.Handle && Target.Width == Width && Target.Height == Height && Target.Format == Format &&
            Target.Layers == 1u)
            return true;
        SDL_GPUTextureCreateInfo Info{};
        Info.type = SDL_GPU_TEXTURETYPE_2D;
        Info.format = Format;
        Info.usage = Depth ? SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET
                           : SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        Info.width = Width;
        Info.height = Height;
        Info.layer_count_or_depth = 1;
        Info.num_levels = 1;
        Info.sample_count = SDL_GPU_SAMPLECOUNT_1;
        auto* Device = Kernel_.Gpu().GpuDevice();
        auto* Handle = SDL_CreateGPUTexture(Device, &Info);
        if (!Handle)
            return false;
        if (Target.Handle)
            SDL_ReleaseGPUTexture(Device, Target.Handle);
        Target = {Handle, Width, Height, 1u, Format, SDL_GPU_SAMPLECOUNT_1, false, false};
        return true;
    }

    bool VrPresenter::EnsureLayeredColor(Texture& Target, Uint32 Width, Uint32 Height, SDL_GPUTextureFormat Format,
                                         SDL_GPUSampleCount Samples, bool Transient, bool Subsampled, bool SamplerUsage)
    {
        if (!Width || !Height || Format == SDL_GPU_TEXTUREFORMAT_INVALID)
            return false;
        const bool EffectiveTransient = Transient && Kernel_.Gpu().Capabilities().TransientTextures;
        if (Target.Handle && Target.Width == Width && Target.Height == Height && Target.Layers == 2u &&
            Target.Format == Format && Target.Samples == Samples && Target.Transient == EffectiveTransient &&
            Target.Subsampled == Subsampled)
            return true;
        SDL_GPUTextureCreateInfo Info{};
        Info.type = SDL_GPU_TEXTURETYPE_2D_ARRAY;
        Info.format = Format;
        Info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        if (SamplerUsage && !EffectiveTransient)
            Info.usage |= SDL_GPU_TEXTUREUSAGE_SAMPLER;
        if (EffectiveTransient)
            Info.usage |= SDL_GPU_TEXTUREUSAGE_TRANSIENT;
        if (Subsampled)
            Info.usage |= SDL_GPU_TEXTUREUSAGE_SUBSAMPLED;
        Info.width = Width;
        Info.height = Height;
        Info.layer_count_or_depth = 2u;
        Info.num_levels = 1u;
        Info.sample_count = Samples;
        auto* Device = Kernel_.Gpu().GpuDevice();
        auto* Handle = SDL_CreateGPUTexture(Device, &Info);
        if (!Handle)
            return false;
        if (Target.Handle)
            SDL_ReleaseGPUTexture(Device, Target.Handle);
        Target = {Handle, Width, Height, 2u, Format, Samples, EffectiveTransient, Subsampled};
        return true;
    }

    bool VrPresenter::EnsureLayeredDepth(Texture& Target, Uint32 Width, Uint32 Height, SDL_GPUTextureFormat Format,
                                         SDL_GPUSampleCount Samples, bool Transient, bool Subsampled)
    {
        if (!Width || !Height || Format == SDL_GPU_TEXTUREFORMAT_INVALID)
            return false;
        const bool EffectiveTransient = Transient && Kernel_.Gpu().Capabilities().TransientTextures;
        if (Target.Handle && Target.Width == Width && Target.Height == Height && Target.Layers == 2u &&
            Target.Format == Format && Target.Samples == Samples && Target.Transient == EffectiveTransient &&
            Target.Subsampled == Subsampled)
            return true;
        auto* Device = Kernel_.Gpu().GpuDevice();
        auto* Handle =
            Kernel_.Gpu().CreateDepthStencilTexture(Width, Height, Format, 2u, Samples, EffectiveTransient, Subsampled);
        if (!Handle)
            return false;
        if (Target.Handle)
            SDL_ReleaseGPUTexture(Device, Target.Handle);
        Target = {Handle, Width, Height, 2u, Format, Samples, EffectiveTransient, Subsampled};
        return true;
    }

    bool VrPresenter::Targets(const std::array<SDL_GPUTexture*, 2>& Images, SDL_GPUTextureFormat Format,
                              bool CopySource, const std::array<Uint32, 2>& Widths,
                              const std::array<Uint32, 2>& Heights, std::array<GpuRenderTarget, 2>& Targets)
    {
        auto& Gpu = Kernel_.Gpu();
        for (std::size_t Eye = 0; Eye < 2; ++Eye)
        {
            if (!Ensure(Depth_[Eye], Widths[Eye], Heights[Eye], Gpu.GpuDepthFormat(), true))
                return false;
            Intermediate_[Eye] =
                !CopySource || Format != Gpu.GpuColorFormat() || Kernel_.Renderer().HasFinalColorTransform();
            if (!Ensure(Color_[Eye], Widths[Eye], Heights[Eye], Gpu.GpuColorFormat()))
                return false;
            Eyes_[Eye] = {Images[Eye], Widths[Eye], Heights[Eye], 1u, Format};
            Targets[Eye] = {Intermediate_[Eye] ? Color_[Eye].Handle : Images[Eye],
                            Depth_[Eye].Handle,
                            Gpu.GpuColorFormat(),
                            Gpu.GpuDepthFormat(),
                            Widths[Eye],
                            Heights[Eye]};
        }
        return true;
    }

    bool VrPresenter::LayeredTarget(const VrLayeredTargetConfig& Config, GpuStereoRenderTarget& OutTarget)
    {
        auto& Gpu = Kernel_.Gpu();
        SDL_GPUDevice* Device = Gpu.GpuDevice();
        if (!Device || !Config.SwapchainImage || !Config.Width || !Config.Height ||
            Config.SwapchainFormat == SDL_GPU_TEXTUREFORMAT_INVALID)
            return false;

        const bool NeedsIntermediate = !Config.CopySource || Config.SwapchainFormat != Gpu.GpuColorFormat() ||
                                       Kernel_.Renderer().HasFinalColorTransform() || Config.RrmUnpack ||
                                       Config.Subsampled;
        const SDL_GPUTextureFormat RenderColorFormat =
            NeedsIntermediate ? Gpu.GpuColorFormat() : Config.SwapchainFormat;
        const SDL_GPUTextureFormat DepthFormat = Gpu.GpuDepthFormat();

        SDL_GPUSampleCount Samples = SDL_GPU_SAMPLECOUNT_1;
        if (Config.RequestedSamples != SDL_GPU_SAMPLECOUNT_1 && Gpu.SupportsMultiviewMsaa() &&
            SDL_GPUTextureSupportsSampleCount(Device, RenderColorFormat, Config.RequestedSamples) &&
            SDL_GPUTextureSupportsSampleCount(Device, DepthFormat, Config.RequestedSamples))
        {
            Samples = Config.RequestedSamples;
        }

        if (!EnsureLayeredDepth(LayeredDepth_, Config.Width, Config.Height, DepthFormat, Samples, true,
                                Config.Subsampled))
            return false;
        if (Config.NeedsDepthStore &&
            !EnsureLayeredDepth(LayeredStorableDepth_, Config.Width, Config.Height, DepthFormat, Samples, false,
                                Config.Subsampled))
            return false;

        SDL_GPUTexture* Target1x = Config.SwapchainImage;
        if (NeedsIntermediate)
        {
            if (!EnsureLayeredColor(LayeredColor_, Config.Width, Config.Height, RenderColorFormat,
                                    SDL_GPU_SAMPLECOUNT_1, false, Config.Subsampled, true))
                return false;
            Target1x = LayeredColor_.Handle;
        }

        SDL_GPUTexture* RenderColor = Target1x;
        SDL_GPUTexture* ResolveColor = nullptr;
        if (Samples != SDL_GPU_SAMPLECOUNT_1)
        {
            // Transient MSAA color uses zero RAM when single-pass; multi-pass (reflection/shadow) requires store.
            const bool TransientMsaa = !Config.NeedsDepthStore;
            if (!EnsureLayeredColor(LayeredMsaaColor_, Config.Width, Config.Height, RenderColorFormat, Samples,
                                    TransientMsaa, Config.Subsampled, false))
                return false;
            RenderColor = LayeredMsaaColor_.Handle;
            ResolveColor = Target1x;
        }

        LayeredEye_ = {Config.SwapchainImage, Config.Width, Config.Height, 2u, Config.SwapchainFormat};
        LayeredIntermediate_ = NeedsIntermediate;
        LayeredCopySource_ = Config.CopySource;
        LayeredSubsampled_ = Config.Subsampled;
        LayeredSamples_ = Samples;

        OutTarget = {};
        OutTarget.Color = RenderColor;
        OutTarget.ResolveColor = ResolveColor;
        OutTarget.Depth = LayeredDepth_.Handle;
        OutTarget.StorableDepth = Config.NeedsDepthStore ? LayeredStorableDepth_.Handle : nullptr;
        OutTarget.ColorFormat = RenderColorFormat;
        OutTarget.DepthFormat = DepthFormat;
        OutTarget.SampleCount = Samples;
        OutTarget.Width = Config.Width;
        OutTarget.Height = Config.Height;
        OutTarget.FoveationMap = Config.FoveationMap;
        OutTarget.RasterizationRateMap = Config.RasterizationRateMap;
        return true;
    }

    bool VrPresenter::LayeredFallbackTargets(std::array<GpuRenderTarget, 2>& OutTargets)
    {
        auto& Gpu = Kernel_.Gpu();
        if (!LayeredEye_.Handle || !LayeredEye_.Width || !LayeredEye_.Height)
            return false;
        const bool NeedsIntermediate = !LayeredCopySource_ || LayeredEye_.Format != Gpu.GpuColorFormat() ||
                                       Kernel_.Renderer().HasFinalColorTransform();
        SDL_GPUTexture* ColorHandle = LayeredEye_.Handle;
        if (NeedsIntermediate)
        {
            if (!EnsureLayeredColor(LayeredColor_, LayeredEye_.Width, LayeredEye_.Height, Gpu.GpuColorFormat(),
                                    SDL_GPU_SAMPLECOUNT_1, false, false, true))
                return false;
            ColorHandle = LayeredColor_.Handle;
        }
        if (!EnsureLayeredDepth(LayeredStorableDepth_, LayeredEye_.Width, LayeredEye_.Height, Gpu.GpuDepthFormat(),
                                SDL_GPU_SAMPLECOUNT_1, false, false))
            return false;
        LayeredIntermediate_ = NeedsIntermediate;
        LayeredSubsampled_ = false;
        LayeredSamples_ = SDL_GPU_SAMPLECOUNT_1;
        for (Uint32 Eye = 0; Eye < 2u; ++Eye)
        {
            OutTargets[Eye] = {ColorHandle,
                               LayeredStorableDepth_.Handle,
                               Gpu.GpuColorFormat(),
                               Gpu.GpuDepthFormat(),
                               LayeredEye_.Width,
                               LayeredEye_.Height,
                               Eye,
                               Eye};
        }
        return true;
    }

    SDL_GPUGraphicsPipeline* VrPresenter::Pipeline(SDL_GPUTextureFormat Format)
    {
        if (auto It = Pipelines_.find(Format); It != Pipelines_.end())
            return It->second;
        SDL_GPUGraphicsPipeline* PipelineHandle = Kernel_.Gpu().CreateTransferPipeline(Format);
        if (PipelineHandle)
            Pipelines_.emplace(Format, PipelineHandle);
        return PipelineHandle;
    }

    SDL_GPUGraphicsPipeline* VrPresenter::ArrayPipeline(SDL_GPUTextureFormat Format, bool Subsampled)
    {
        const auto Key = std::pair{Format, Subsampled};
        if (auto It = ArrayPipelines_.find(Key); It != ArrayPipelines_.end())
            return It->second;
        SDL_GPUGraphicsPipeline* PipelineHandle = Kernel_.Gpu().CreateTransferArrayPipeline(Format, Subsampled);
        if (PipelineHandle)
            ArrayPipelines_.emplace(Key, PipelineHandle);
        return PipelineHandle;
    }

    SDL_GPUSampler* VrPresenter::ClampLinearSampler()
    {
        if (ClampLinearSampler_)
            return ClampLinearSampler_;
        SDL_GPUDevice* Device = Kernel_.Gpu().GpuDevice();
        if (!Device)
            return nullptr;
        SDL_GPUSamplerCreateInfo Info{};
        Info.min_filter = SDL_GPU_FILTER_LINEAR;
        Info.mag_filter = SDL_GPU_FILTER_LINEAR;
        Info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
        Info.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        Info.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        Info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        ClampLinearSampler_ = SDL_CreateGPUSampler(Device, &Info);
        return ClampLinearSampler_;
    }

    bool VrPresenter::Transfer(SDL_GPUCommandBuffer* Commands, SDL_GPUTexture* Source,
                               SDL_GPUTextureFormat SourceFormat, const Texture& Destination, const glm::vec4& Rect,
                               const std::array<float, 3>& Scale, bool Clear)
    {
        auto* PipelineValue = Pipeline(Destination.Format);
        if (!PipelineValue || !Source || !Destination.Handle)
            return false;
        SDL_GPUColorTargetInfo Color{};
        Color.texture = Destination.Handle;
        Color.clear_color = {0, 0, 0, 1};
        Color.load_op = Clear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
        Color.store_op = SDL_GPU_STOREOP_STORE;
        auto* Pass = SDL_BeginGPURenderPass(Commands, &Color, 1, nullptr);
        if (!Pass)
            return false;
        SDL_BindGPUGraphicsPipeline(Pass, PipelineValue);
        SDL_GPUViewport Viewport{Rect.x, Rect.y, Rect.z, Rect.w, 0, 1};
        SDL_SetGPUViewport(Pass, &Viewport);
        // Sampling sRGB already decodes it. Return to DBC's encoded-value domain before gain.
        const std::array<float, 8> Uniforms{
            Scale[0], Scale[1], Scale[2], Srgb(Destination.Format) ? 1.0f : 0.0f, Srgb(SourceFormat) ? 1.0f : 0.0f,
            0,        0,        0};
        SDL_PushGPUFragmentUniformData(Commands, 0, Uniforms.data(), sizeof(Uniforms));
        SDL_GPUTextureSamplerBinding Binding{Source, Kernel_.Gpu().GpuSampler()};
        SDL_BindGPUFragmentSamplers(Pass, 0, &Binding, 1);
        SDL_DrawGPUPrimitives(Pass, 3, 1, 0, 0);
        SDL_EndGPURenderPass(Pass);
        return true;
    }

    bool VrPresenter::TransferArrayLayer(SDL_GPUCommandBuffer* Commands, SDL_GPUTexture* Source,
                                         SDL_GPUTextureFormat SourceFormat, SDL_GPUTexture* Destination,
                                         SDL_GPUTextureFormat DestinationFormat, Uint32 DestinationLayer, Uint32 Width,
                                         Uint32 Height, Uint32 SourceLayer, const std::array<float, 3>& Scale,
                                         bool Subsampled, const VrRrmLayerUnpackPlan* RrmPlan)
    {
        auto* PipelineValue = ArrayPipeline(DestinationFormat, Subsampled);
        auto* Sampler = ClampLinearSampler();
        if (!PipelineValue || !Sampler || !Source || !Destination || !Width || !Height)
            return false;

        SDL_GPUColorTargetInfo Color{};
        Color.texture = Destination;
        Color.layer_or_depth_plane = DestinationLayer;
        Color.load_op = SDL_GPU_LOADOP_DONT_CARE;
        Color.store_op = SDL_GPU_STOREOP_STORE;
        auto* Pass = SDL_BeginGPURenderPass(Commands, &Color, 1, nullptr);
        if (!Pass)
            return false;
        SDL_BindGPUGraphicsPipeline(Pass, PipelineValue);
        SDL_GPUTextureSamplerBinding Binding{Source, Sampler};
        SDL_BindGPUFragmentSamplers(Pass, 0u, &Binding, 1u);

        if (RrmPlan && RrmPlan->Compressed)
        {
            DrawRrmSegments(Commands, Pass, *RrmPlan, Width, Height,
                            {0.0f, 0.0f, static_cast<float>(Width), static_cast<float>(Height)}, SourceLayer,
                            SourceFormat, DestinationFormat, Scale, true);
        }
        else
        {
            const SDL_GPUViewport Viewport{0.0f, 0.0f, static_cast<float>(Width), static_cast<float>(Height), 0.0f,
                                           1.0f};
            const SDL_Rect Scissor{0, 0, static_cast<int>(Width), static_cast<int>(Height)};
            SDL_SetGPUViewport(Pass, &Viewport);
            SDL_SetGPUScissor(Pass, &Scissor);
            const TransferArrayUniforms Params{
                {Scale[0], Scale[1], Scale[2], Srgb(DestinationFormat) ? 1.0f : 0.0f},
                {0.0f, 0.0f, 1.0f / static_cast<float>(Width), 1.0f / static_cast<float>(Height)},
                {0.0f, 0.0f, 1.0f, 1.0f},
                {Srgb(SourceFormat) ? 1.0f : 0.0f, static_cast<float>(SourceLayer), 1.0f, 0.0f}};
            SDL_PushGPUFragmentUniformData(Commands, 0u, &Params, sizeof(Params));
            SDL_DrawGPUPrimitives(Pass, 3u, 1u, 0u, 0u);
        }
        SDL_EndGPURenderPass(Pass);
        return true;
    }

    bool VrPresenter::PreviewSize(Uint32& Width, Uint32& Height) const
    {
        int W = 0, H = 0;
        if (Kernel_.Core().Window())
            SDL_GetWindowSizeInPixels(Kernel_.Core().Window(), &W, &H);
        Width =
            W > 0 ? static_cast<Uint32>(W)
                  : (Preview_.Width ? Preview_.Width : static_cast<Uint32>(std::max(1, Kernel_.Core().WindowWidth())));
        Height = H > 0 ? static_cast<Uint32>(H)
                       : (Preview_.Height ? Preview_.Height
                                          : static_cast<Uint32>(std::max(1, Kernel_.Core().WindowHeight())));
        return Width && Height;
    }

    bool VrPresenter::ShouldUpdatePreview() const
    {
        if (Kernel_.Core().Headless() || !Preview_.Handle)
            return true;
        auto* Window = Kernel_.Core().Window();
        if (!Window)
            return false;
        return (SDL_GetWindowFlags(Window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) == 0;
    }

    bool VrPresenter::Present(SDL_GPUCommandBuffer* Commands, const std::array<SDL_GPUTexture*, 2>& Images,
                              VrPreviewMode Mode)
    {
        const auto Scale = Kernel_.Renderer().FinalColorScale();
        const bool NeedPreview = ShouldUpdatePreview();
        for (std::size_t Eye = 0; Eye < 2; ++Eye)
        {
            if (Intermediate_[Eye])
            {
                if (!Transfer(Commands, Color_[Eye].Handle, Color_[Eye].Format, Eyes_[Eye],
                              {0, 0, Eyes_[Eye].Width, Eyes_[Eye].Height}, Scale, true))
                    return false;
            }
            else if (NeedPreview)
            {
                // XR images remain color attachments outside passes. Copy to an ordinary
                // sampled texture instead of treating the runtime image as SDL sampler storage.
                auto* Copy = SDL_BeginGPUCopyPass(Commands);
                if (!Copy)
                    return false;
                SDL_GPUTextureLocation Source{};
                Source.texture = Images[Eye];
                SDL_GPUTextureLocation Destination{};
                Destination.texture = Color_[Eye].Handle;
                SDL_CopyGPUTextureToTexture(Copy, &Source, &Destination, Eyes_[Eye].Width, Eyes_[Eye].Height, 1, true);
                SDL_EndGPUCopyPass(Copy);
            }
        }
        PreviewUpdated_ = false;
        if (!NeedPreview)
            return true;
        Uint32 Width = 0, Height = 0;
        if (!PreviewSize(Width, Height) || !Ensure(PendingPreview_, Width, Height, Kernel_.Gpu().GpuColorFormat()))
            return false;
        const int Count = Mode == VrPreviewMode::Both ? 2 : 1;
        for (int Slot = 0; Slot < Count; ++Slot)
        {
            const std::size_t Eye = Mode == VrPreviewMode::Right ? 1 : static_cast<std::size_t>(Slot);
            const float W = static_cast<float>(Width) / Count;
            const auto Rect =
                VrTracking::Letterbox(Slot * W, 0, W, static_cast<float>(Height), static_cast<float>(Eyes_[Eye].Width),
                                      static_cast<float>(Eyes_[Eye].Height));
            auto* Source = Color_[Eye].Handle;
            const auto SourceFormat = Color_[Eye].Format;
            const auto Gain = Intermediate_[Eye] ? Scale : std::array<float, 3>{1, 1, 1};
            if (!Transfer(Commands, Source, SourceFormat, PendingPreview_, Rect, Gain, Slot == 0))
                return false;
        }
        PreviewUpdated_ = true;
        return true;
    }

    bool VrPresenter::PresentLayered(SDL_GPUCommandBuffer* Commands, SDL_GPUTexture* SwapchainImage, VrPreviewMode Mode,
                                     const VrRasterizationRateMap* Rrm)
    {
        if (!Commands || !SwapchainImage || !LayeredEye_.Width || !LayeredEye_.Height)
            return false;
        const auto Scale = Kernel_.Renderer().FinalColorScale();
        const bool RrmCompressed = Rrm && Rrm->Compressed();

        if (LayeredIntermediate_)
        {
            for (Uint32 Eye = 0; Eye < 2u; ++Eye)
            {
                const VrRrmLayerUnpackPlan* Plan = RrmCompressed ? &Rrm->LayerPlan(Eye) : nullptr;
                if (!TransferArrayLayer(Commands, LayeredColor_.Handle, LayeredColor_.Format, SwapchainImage,
                                        LayeredEye_.Format, Eye, LayeredEye_.Width, LayeredEye_.Height, Eye, Scale,
                                        LayeredSubsampled_, Plan))
                    return false;
            }
        }

        PreviewUpdated_ = false;
        if (!ShouldUpdatePreview())
            return true;

        SDL_GPUTexture* PreviewSource = LayeredColor_.Handle;
        SDL_GPUTextureFormat PreviewSourceFormat = LayeredColor_.Format;
        bool PreviewSubsampled = LayeredSubsampled_;
        bool PreviewUseRrm = RrmCompressed && LayeredIntermediate_;
        if (!LayeredIntermediate_)
        {
            if (!EnsureLayeredColor(LayeredPreviewSource_, LayeredEye_.Width, LayeredEye_.Height, LayeredEye_.Format,
                                    SDL_GPU_SAMPLECOUNT_1, false, false, true))
                return false;
            auto* Copy = SDL_BeginGPUCopyPass(Commands);
            if (!Copy)
                return false;
            for (Uint32 Layer = 0; Layer < 2u; ++Layer)
            {
                SDL_GPUTextureLocation Source{};
                Source.texture = SwapchainImage;
                Source.layer = Layer;
                SDL_GPUTextureLocation Destination{};
                Destination.texture = LayeredPreviewSource_.Handle;
                Destination.layer = Layer;
                SDL_CopyGPUTextureToTexture(Copy, &Source, &Destination, LayeredEye_.Width, LayeredEye_.Height, 1u,
                                            Layer == 0u);
            }
            SDL_EndGPUCopyPass(Copy);
            PreviewSource = LayeredPreviewSource_.Handle;
            PreviewSourceFormat = LayeredPreviewSource_.Format;
            PreviewSubsampled = false;
            PreviewUseRrm = false;
        }

        Uint32 Width = 0, Height = 0;
        if (!PreviewSize(Width, Height) || !Ensure(PendingPreview_, Width, Height, Kernel_.Gpu().GpuColorFormat()))
            return false;
        auto* PipelineValue = ArrayPipeline(PendingPreview_.Format, PreviewSubsampled);
        auto* Sampler = ClampLinearSampler();
        if (!PipelineValue || !Sampler || !PreviewSource)
            return false;

        // Single-pass desktop mirror composition: clear black letterbox bars once and draw 1 or 2 eyes.
        SDL_GPUColorTargetInfo Color{};
        Color.texture = PendingPreview_.Handle;
        Color.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
        Color.load_op = SDL_GPU_LOADOP_CLEAR;
        Color.store_op = SDL_GPU_STOREOP_STORE;
        auto* Pass = SDL_BeginGPURenderPass(Commands, &Color, 1u, nullptr);
        if (!Pass)
            return false;
        SDL_BindGPUGraphicsPipeline(Pass, PipelineValue);
        SDL_GPUTextureSamplerBinding Binding{PreviewSource, Sampler};
        SDL_BindGPUFragmentSamplers(Pass, 0u, &Binding, 1u);

        const int Count = Mode == VrPreviewMode::Both ? 2 : 1;
        const auto Gain = LayeredIntermediate_ ? Scale : std::array<float, 3>{1.0f, 1.0f, 1.0f};
        const float DstSrgb = Srgb(PendingPreview_.Format) ? 1.0f : 0.0f;
        const float SrcSrgb = Srgb(PreviewSourceFormat) ? 1.0f : 0.0f;
        for (int Slot = 0; Slot < Count; ++Slot)
        {
            const Uint32 Eye = Mode == VrPreviewMode::Right ? 1u : static_cast<Uint32>(Slot);
            const float SlotW = static_cast<float>(Width) / static_cast<float>(Count);
            const glm::vec4 Rect = VrTracking::Letterbox(
                static_cast<float>(Slot) * SlotW, 0.0f, SlotW, static_cast<float>(Height),
                static_cast<float>(LayeredEye_.Width), static_cast<float>(LayeredEye_.Height));
            if (PreviewUseRrm)
            {
                DrawRrmSegments(Commands, Pass, Rrm->LayerPlan(Eye), LayeredEye_.Width, LayeredEye_.Height, Rect, Eye,
                                PreviewSourceFormat, PendingPreview_.Format, Gain, true);
            }
            else
            {
                const SDL_GPUViewport Viewport{Rect.x, Rect.y, Rect.z, Rect.w, 0.0f, 1.0f};
                const int ScX0 = static_cast<int>(std::floor(Rect.x));
                const int ScY0 = static_cast<int>(std::floor(Rect.y));
                const int ScX1 = static_cast<int>(std::ceil(Rect.x + Rect.z));
                const int ScY1 = static_cast<int>(std::ceil(Rect.y + Rect.w));
                const SDL_Rect Scissor{ScX0, ScY0, std::max(1, ScX1 - ScX0), std::max(1, ScY1 - ScY0)};
                SDL_SetGPUViewport(Pass, &Viewport);
                SDL_SetGPUScissor(Pass, &Scissor);
                const TransferArrayUniforms Params{{Gain[0], Gain[1], Gain[2], DstSrgb},
                                                   {Rect.x, Rect.y, 1.0f / Rect.z, 1.0f / Rect.w},
                                                   {0.0f, 0.0f, 1.0f, 1.0f},
                                                   {SrcSrgb, static_cast<float>(Eye), 1.0f, 0.0f}};
                SDL_PushGPUFragmentUniformData(Commands, 0u, &Params, sizeof(Params));
                SDL_DrawGPUPrimitives(Pass, 3u, 1u, 0u, 0u);
            }
        }
        SDL_EndGPURenderPass(Pass);
        PreviewUpdated_ = true;
        return true;
    }

    bool VrPresenter::Mirror(GpuCommandBuffer& Commands)
    {
        auto* Window = Kernel_.Core().Window();
        if (!Window || (SDL_GetWindowFlags(Window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)))
            return true;
        SDL_GPUTexture* MirrorSource = PreviewUpdated_ ? PendingPreview_.Handle : Preview_.Handle;
        const Uint32 SrcW = PreviewUpdated_ ? PendingPreview_.Width : Preview_.Width;
        const Uint32 SrcH = PreviewUpdated_ ? PendingPreview_.Height : Preview_.Height;
        if (!MirrorSource || !SrcW || !SrcH)
            return true;
        SDL_GPUTexture* Image = nullptr;
        Uint32 Width = 0, Height = 0;
        if (!Commands.TryAcquireSwapchain(Window, &Image, &Width, &Height))
            return false;
        if (!Image || !Width || !Height)
            return true;
        SDL_GPUBlitInfo Blit{};
        Blit.source.texture = MirrorSource;
        Blit.source.w = SrcW;
        Blit.source.h = SrcH;
        Blit.destination.texture = Image;
        Blit.destination.w = Width;
        Blit.destination.h = Height;
        Blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
        Blit.filter = SDL_GPU_FILTER_LINEAR;
        SDL_BlitGPUTexture(Commands.Get(), &Blit);
        return true;
    }

    void VrPresenter::Commit()
    {
        if (PreviewUpdated_)
        {
            std::swap(Preview_, PendingPreview_);
            PreviewUpdated_ = false;
        }
    }

    SDL_Surface* VrPresenter::Capture()
    {
        if (!Preview_.Handle)
        {
            Uint32 Width = 0, Height = 0;
            PreviewSize(Width, Height);
            auto* Surface =
                SDL_CreateSurface(static_cast<int>(Width), static_cast<int>(Height), SDL_PIXELFORMAT_RGBA32);
            if (Surface)
                SDL_FillSurfaceRect(Surface, nullptr, SDL_MapSurfaceRGBA(Surface, 0, 0, 0, 255));
            return Surface;
        }
        auto* Device = Kernel_.Gpu().GpuDevice();
        const std::uint64_t Bytes = static_cast<std::uint64_t>(Preview_.Width) * Preview_.Height * 4;
        if (Bytes > std::numeric_limits<Uint32>::max())
            return nullptr;
        SDL_GPUTransferBufferCreateInfo Info{};
        Info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        Info.size = static_cast<Uint32>(Bytes);
        auto* Buffer = SDL_CreateGPUTransferBuffer(Device, &Info);
        if (!Buffer)
            return nullptr;
        GpuCommandBuffer Commands(SDL_AcquireGPUCommandBuffer(Device));
        SDL_Surface* Surface = nullptr;
        if (Commands.Get())
        {
            if (auto* Copy = SDL_BeginGPUCopyPass(Commands.Get()))
            {
                SDL_GPUTextureRegion Source{};
                Source.texture = Preview_.Handle;
                Source.w = Preview_.Width;
                Source.h = Preview_.Height;
                Source.d = 1;
                SDL_GPUTextureTransferInfo Destination{};
                Destination.transfer_buffer = Buffer;
                SDL_DownloadFromGPUTexture(Copy, &Source, &Destination);
                SDL_EndGPUCopyPass(Copy);
                if (auto* Fence = Commands.SubmitAndAcquireFence())
                {
                    if (SDL_WaitForGPUFences(Device, true, &Fence, 1))
                    {
                        if (const auto* Mapped =
                                static_cast<const Uint8*>(SDL_MapGPUTransferBuffer(Device, Buffer, false)))
                        {
                            const bool Bgra = Preview_.Format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM ||
                                              Preview_.Format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB;
                            Surface =
                                SDL_CreateSurface(static_cast<int>(Preview_.Width), static_cast<int>(Preview_.Height),
                                                  Bgra ? SDL_PIXELFORMAT_BGRA32 : SDL_PIXELFORMAT_RGBA32);
                            if (Surface)
                                for (Uint32 Row = 0; Row < Preview_.Height; ++Row)
                                    SDL_memcpy(static_cast<Uint8*>(Surface->pixels) + Row * Surface->pitch,
                                               Mapped + Row * Preview_.Width * 4, Preview_.Width * 4);
                            SDL_UnmapGPUTransferBuffer(Device, Buffer);
                        }
                    }
                    SDL_ReleaseGPUFence(Device, Fence);
                }
            }
        }
        SDL_ReleaseGPUTransferBuffer(Device, Buffer);
        if (!Surface)
            DBC_LOG_WARN("VR preview readback failed: {}", SDL_GetError());
        return Surface;
    }
} // namespace dbc
