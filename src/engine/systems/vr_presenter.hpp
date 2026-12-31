#pragma once

#include "render_view.hpp"
#include "renderer_system.hpp"
#include "vr_foveation.hpp"
#include "vr_system.hpp"
#include <map>
#include <utility>

namespace dbc
{
    class EngineKernel;
    class GpuCommandBuffer;

    struct VrLayeredTargetConfig
    {
        SDL_GPUTexture* SwapchainImage = nullptr;
        SDL_GPUTextureFormat SwapchainFormat = SDL_GPU_TEXTUREFORMAT_INVALID;
        bool CopySource = true;
        Uint32 Width = 0;
        Uint32 Height = 0;
        SDL_GPUSampleCount RequestedSamples = SDL_GPU_SAMPLECOUNT_1;
        bool NeedsDepthStore = false;
        bool Subsampled = false;
        bool RrmUnpack = false;
        SDL_GPUTexture* FoveationMap = nullptr;
        SDL_GPURasterizationRateMap* RasterizationRateMap = nullptr;
    };

    class VrPresenter
    {
      public:
        explicit VrPresenter(EngineKernel& Kernel) : Kernel_(Kernel) {}

        ~VrPresenter();
        void Reset();

        // Legacy / fallback 2x 1-layer eye target path.
        bool Targets(const std::array<SDL_GPUTexture*, 2>& Images, SDL_GPUTextureFormat Format, bool CopySource,
                     const std::array<Uint32, 2>& Widths, const std::array<Uint32, 2>& Heights,
                     std::array<GpuRenderTarget, 2>& Targets);
        bool Present(SDL_GPUCommandBuffer* Commands, const std::array<SDL_GPUTexture*, 2>& Images, VrPreviewMode Mode);

        // Single-pass 2-layer 2D_ARRAY target path (transient depth, optional transient MSAA, RRM/subsampled unpack).
        bool LayeredTarget(const VrLayeredTargetConfig& Config, GpuStereoRenderTarget& OutTarget);
        // Builds per-eye GpuRenderTarget descriptors pointing into layers 0/1 of the active layered target
        // (used for automatic 2-pass fallback on frames with LOAD EFFECT custom shaders).
        bool LayeredFallbackTargets(std::array<GpuRenderTarget, 2>& OutTargets);
        bool PresentLayered(SDL_GPUCommandBuffer* Commands, SDL_GPUTexture* SwapchainImage, VrPreviewMode Mode,
                            const VrRasterizationRateMap* Rrm = nullptr);

        bool Mirror(GpuCommandBuffer& Commands);
        void Commit();
        SDL_Surface* Capture();

        [[nodiscard]] SDL_GPUTexture* LayeredDepthTexture() const
        {
            return LayeredDepth_.Handle;
        }

        [[nodiscard]] SDL_GPUTexture* LayeredMsaaColorTexture() const
        {
            return LayeredMsaaColor_.Handle;
        }

        [[nodiscard]] bool UsingLayeredIntermediate() const
        {
            return LayeredIntermediate_;
        }

        [[nodiscard]] SDL_GPUSampleCount ActiveLayeredSamples() const
        {
            return LayeredSamples_;
        }

      private:
        struct Texture
        {
            SDL_GPUTexture* Handle = nullptr;
            Uint32 Width = 0;
            Uint32 Height = 0;
            Uint32 Layers = 1;
            SDL_GPUTextureFormat Format = SDL_GPU_TEXTUREFORMAT_INVALID;
            SDL_GPUSampleCount Samples = SDL_GPU_SAMPLECOUNT_1;
            bool Transient = false;
            bool Subsampled = false;
        };

        bool Ensure(Texture& Target, Uint32 Width, Uint32 Height, SDL_GPUTextureFormat Format, bool Depth = false);
        bool EnsureLayeredColor(Texture& Target, Uint32 Width, Uint32 Height, SDL_GPUTextureFormat Format,
                                SDL_GPUSampleCount Samples, bool Transient, bool Subsampled, bool SamplerUsage);
        bool EnsureLayeredDepth(Texture& Target, Uint32 Width, Uint32 Height, SDL_GPUTextureFormat Format,
                                SDL_GPUSampleCount Samples, bool Transient, bool Subsampled);
        bool Transfer(SDL_GPUCommandBuffer* Commands, SDL_GPUTexture* Source, SDL_GPUTextureFormat SourceFormat,
                      const Texture& Destination, const glm::vec4& Rect, const std::array<float, 3>& Scale, bool Clear);
        bool TransferArrayLayer(SDL_GPUCommandBuffer* Commands, SDL_GPUTexture* Source,
                                SDL_GPUTextureFormat SourceFormat, SDL_GPUTexture* Destination,
                                SDL_GPUTextureFormat DestinationFormat, Uint32 DestinationLayer, Uint32 Width,
                                Uint32 Height, Uint32 SourceLayer, const std::array<float, 3>& Scale, bool Subsampled,
                                const VrRrmLayerUnpackPlan* RrmPlan);
        SDL_GPUGraphicsPipeline* Pipeline(SDL_GPUTextureFormat Format);
        SDL_GPUGraphicsPipeline* ArrayPipeline(SDL_GPUTextureFormat Format, bool Subsampled);
        SDL_GPUSampler* ClampLinearSampler();
        bool PreviewSize(Uint32& Width, Uint32& Height) const;
        bool ShouldUpdatePreview() const;

        EngineKernel& Kernel_;
        std::array<Texture, 2> Depth_{};
        std::array<Texture, 2> Color_{};
        std::array<Texture, 2> Eyes_{};
        std::array<bool, 2> Intermediate_{};

        Texture LayeredDepth_{};
        Texture LayeredStorableDepth_{};
        Texture LayeredColor_{};
        Texture LayeredMsaaColor_{};
        Texture LayeredPreviewSource_{};
        Texture LayeredEye_{};
        bool LayeredIntermediate_ = false;
        bool LayeredCopySource_ = true;
        bool LayeredSubsampled_ = false;
        SDL_GPUSampleCount LayeredSamples_ = SDL_GPU_SAMPLECOUNT_1;

        Texture Preview_{};
        Texture PendingPreview_{};
        bool PreviewUpdated_ = false;
        SDL_GPUSampler* ClampLinearSampler_ = nullptr;
        std::map<SDL_GPUTextureFormat, SDL_GPUGraphicsPipeline*> Pipelines_;
        std::map<std::pair<SDL_GPUTextureFormat, bool>, SDL_GPUGraphicsPipeline*> ArrayPipelines_;
    };
} // namespace dbc
