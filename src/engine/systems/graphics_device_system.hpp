#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct SDL_Surface;

namespace dbc
{
    class EngineKernel;
    class GpuCommandBuffer;
    struct GpuFragmentUniforms;
    struct GpuVertexUniforms;

    struct GpuPassTiming
    {
        static constexpr std::size_t MaxNameLength = 48;
        std::array<char, MaxNameLength> Name{};
        double DurationMs = 0.0;
    };

    struct GpuCapabilities
    {
        bool IsMetalDriver = false;
        bool IsVulkanDriver = false;
        bool TransientTextures = false;
        bool PipelineCache = false;
        bool PersistentMappedBuffers = false;
        bool CommandBufferTiming = false;
        bool TimestampQueries = false;
        bool MultiviewMsaa = false;
        Uint32 MultiviewMaxViews = 0;
        Uint32 MaxViewports = 1;
        SDL_GPUFoveationCapabilities Foveation{};
        bool FoveationSupported = false;
    };

    enum class PipelineShader : std::uint8_t
    {
        TriFull,
        TriOpaque,
        TriSimple,
        TriSimpleOpaque,
        MeshFull,
        MeshOpaque,
        MeshSimple,
        MeshSimpleOpaque,
        TerrainFull,
        TerrainOpaque,
        TerrainSimpleOpaque,
        TerrainDepth,
        ShadowDepth,
        ShadowNearCap,
        ShadowVolume,
    };

    enum class PipelineBlend : std::uint8_t
    {
        Opaque,
        Alpha,
        Additive,
        Ghost0,
        Ghost1,
        Ghost2,
        Ghost3,
        Ghost4,
        ColorWriteOff,
    };

    enum class PipelineStencilMode : std::uint8_t
    {
        None,
        ReflectionWrite,
        ReflectionTest,
        ShadowVolumeCount,
        ShadowOverlayTest,
    };

    enum class SpaceWarpShaderKind : std::uint8_t
    {
        Cpu,
        Terrain,
        Mesh,
        Sky,
    };

    struct PipelineKey
    {
        PipelineShader Shader = PipelineShader::TriFull;
        PipelineBlend Blend = PipelineBlend::Opaque;
        PipelineStencilMode Stencil = PipelineStencilMode::None;
        SDL_GPUTextureFormat ColorFormat = SDL_GPU_TEXTUREFORMAT_INVALID;
        SDL_GPUTextureFormat DepthFormat = SDL_GPU_TEXTUREFORMAT_INVALID;
        SDL_GPUSampleCount SampleCount = SDL_GPU_SAMPLECOUNT_1;
        Uint8 ViewMask = 0;
        bool CullBack = false;
        bool ClockwiseFront = false;
        bool DepthClip = true;
        bool Wireframe = false;
        bool DepthTest = true;
        bool DepthWrite = true;
        bool EnableFoveation = false;

        bool operator==(const PipelineKey&) const = default;
    };

    struct PipelineKeyHash
    {
        std::size_t operator()(const PipelineKey& Key) const noexcept
        {
            std::uint64_t H = static_cast<std::uint64_t>(Key.Shader);
            H = (H << 4) | static_cast<std::uint64_t>(Key.Blend);
            H = (H << 3) | static_cast<std::uint64_t>(Key.Stencil);
            H = (H << 8) | static_cast<std::uint64_t>(Key.ViewMask);
            H = (H << 3) | static_cast<std::uint64_t>(Key.SampleCount);
            H = (H << 1) | (Key.CullBack ? 1u : 0u);
            H = (H << 1) | (Key.ClockwiseFront ? 1u : 0u);
            H = (H << 1) | (Key.DepthClip ? 1u : 0u);
            H = (H << 1) | (Key.Wireframe ? 1u : 0u);
            H = (H << 1) | (Key.DepthTest ? 1u : 0u);
            H = (H << 1) | (Key.DepthWrite ? 1u : 0u);
            H = (H << 1) | (Key.EnableFoveation ? 1u : 0u);
            const std::uint64_t Fmt = (static_cast<std::uint64_t>(Key.ColorFormat) << 16) ^
                                      static_cast<std::uint64_t>(Key.DepthFormat);
            H ^= Fmt + 0x9e3779b97f4a7c15ull + (H << 6) + (H >> 2);
            return static_cast<std::size_t>(H);
        }
    };

    struct DynamicBufferSlice
    {
        SDL_GPUBuffer* Buffer = nullptr;
        Uint32 Offset = 0;
        std::byte* Mapped = nullptr;
        bool Persistent = false;
        bool Unmapped = false;
    };

    class GraphicsDeviceSystem
    {
      public:
        enum class EffectParameterKind : std::uint8_t
        {
            Boolean,
            Integer,
            Float,
            Vector,
            Matrix,
            Opaque,
        };

        struct EffectParameterInfo
        {
            std::string Name;
            EffectParameterKind Kind = EffectParameterKind::Opaque;
            bool Automatic = false;
            int LegacyClass = 0;
            int LegacyType = 0;
        };

        explicit GraphicsDeviceSystem(EngineKernel& Kernel);
        ~GraphicsDeviceSystem();

        // --- Shared device configuration, capabilities & Vulkan pipeline cache ---

        static bool ConfigureDeviceProperties(SDL_PropertiesID Props, const char* Driver, bool DebugMode,
                                              std::span<const std::byte> PipelineCache = {});
        static std::string DefaultPipelineCachePath();
        static std::vector<std::byte> LoadPipelineCacheData(const std::string& Path = {});
        void SetPipelineCachePath(std::string Path);
        bool SavePipelineCache();
        void QueryCapabilities();

        [[nodiscard]] const GpuCapabilities& Capabilities() const
        {
            return Capabilities_;
        }

        [[nodiscard]] bool SupportsMultiview() const;
        [[nodiscard]] bool SupportsMultiviewMsaa() const;

        // Android Vulkan hardware pre-transform query helper (opt-in only when caller handles rotation).
        static bool SetSwapchainPretransformAllowed(SDL_Window* Window, bool Allow);
        [[nodiscard]] SDL_GPUSwapchainTransform SwapchainTransform(SDL_Window* Window) const;

        // --- 4-slot fence ring & non-blocking GPU frame / pass timing ---

        void BeginFrameTiming(SDL_GPUCommandBuffer* Commands, bool CollectPasses = false);
        void BeginPassTiming(SDL_GPUCommandBuffer* Commands, std::string_view PassName);
        void CancelPassTiming(SDL_GPUCommandBuffer* Commands);
        void CancelFrameTiming(SDL_GPUCommandBuffer* Commands);
        bool SubmitFrame(GpuCommandBuffer& Commands, double CpuMs = 0.0, bool TrackInFlight = false);
        bool SubmitFrame(SDL_GPUCommandBuffer* Commands, double CpuMs = 0.0, bool TrackInFlight = false);
        void WaitForInFlightFrames(Uint32 MaxInFlight);
        std::optional<double> PollFrameGpuTimeMs(double* OutCpuMs = nullptr);
        [[nodiscard]] std::span<const GpuPassTiming> LastPassTimings() const;
        void ResetFrameTiming();

        // --- GPU texture & dynamic buffer helpers ---

        [[nodiscard]] static SDL_GPUTexture* GetGpuTextureFromSdlTexture(SDL_Texture* Texture);
        [[nodiscard]] SDL_GPUTexture* CreateGpuTextureFromSurface(SDL_Surface* Surface, bool GenerateMipmaps = true);
        // Re-uploads Areas of Surface into an existing texture; when ExternalCmd is provided, records
        // into that command buffer instead of acquiring and submitting a separate one.
        [[nodiscard]] bool UpdateGpuTextureFromSurface(SDL_GPUTexture* Texture, SDL_Surface* Surface,
                                                       std::span<const SDL_Rect> Areas, bool GenerateMipmaps = true,
                                                       SDL_GPUCommandBuffer* ExternalCmd = nullptr);
        [[nodiscard]] SDL_GPUTexture* CreateGpuCubeTextureFromSurfaces(const std::array<SDL_Surface*, 6>& Surfaces,
                                                                       Uint32* MipLevels = nullptr);

        // Allocates a depth-stencil texture (optionally layered, multisampled, transient/memoryless, or subsampled).
        [[nodiscard]] SDL_GPUTexture* CreateDepthStencilTexture(Uint32 Width, Uint32 Height,
                                                                SDL_GPUTextureFormat Format, Uint32 Layers = 1,
                                                                SDL_GPUSampleCount Samples = SDL_GPU_SAMPLECOUNT_1,
                                                                bool Transient = false, bool Subsampled = false);

        // Dynamic per-frame buffer ring (persistent mapped when ManagedFrame && supported, else cycling upload).
        [[nodiscard]] bool BeginDynamicUpload(Uint32 TotalBytes, bool ManagedFrame, DynamicBufferSlice& OutSlice);
        void UnmapDynamicUpload(DynamicBufferSlice& Slice);
        [[nodiscard]] bool FinishDynamicUpload(const DynamicBufferSlice& Slice, Uint32 WrittenBytes,
                                               SDL_GPUCommandBuffer* Cmd, SDL_GPUCopyPass* ExistingCopyPass = nullptr);

        // --- GPU pipeline lifecycle & unified lazy cache ---

        [[nodiscard]] bool CreateGpuWhiteTexture();
        [[nodiscard]] bool CreateGpuPipeline();
        [[nodiscard]] SDL_GPUGraphicsPipeline* GetPipeline(const PipelineKey& Key);
        [[nodiscard]] std::size_t CachedPipelineCount() const
        {
            return Pipelines_.size();
        }

        [[nodiscard]] bool EnsureGpuDepthTarget(Uint32 Width, Uint32 Height, int Index = 0, bool NeedsStore = false);
        [[nodiscard]] bool EnsureGpuCaptureTarget(Uint32 Width, Uint32 Height);
        // Single-command-buffer final gamma transfer using vr_transfer.hlsl (no SDL_Renderer).
        [[nodiscard]] bool RecordFinalColorScale(SDL_GPUCommandBuffer* Cmd, SDL_GPUTexture* Source,
                                                 SDL_GPUTexture* Destination, Uint32 DstX, Uint32 DstY, Uint32 DstW,
                                                 Uint32 DstH, float Red, float Green, float Blue, bool Clear);
        [[nodiscard]] bool EnsureGpuVertexCapacity(Uint32 VertexCount);
        [[nodiscard]] bool EnsureGpuVertexBufferBytes(Uint32 TotalBytes);
        void DestroyGpuBackend();

        SDL_GPUTextureFormat GpuColorFormat() const
        {
            return GpuColorFormat_;
        }

        // --- DBPro effects ---

        bool LoadEffect(const std::string& Path, int EffectId, int TextureFlag, int DoNotGenerateExtraData = 0,
                        std::string* Error = nullptr);
        bool DeleteEffect(int EffectId, std::string* Error = nullptr);
        [[nodiscard]] int EffectExist(int EffectId) const;
        bool SetEffectOn(int ObjectId, const std::string& Path, int TextureFlag, std::string* Error = nullptr);
        void DeleteObjectEffect(int ObjectId);
        [[nodiscard]] bool HasEffect(int EffectId) const;
        [[nodiscard]] bool EffectUsesObjectTexture(int EffectId) const;
        [[nodiscard]] bool EffectDoesNotGenerateExtraData(int EffectId) const;
        [[nodiscard]] Uint32 EffectFragmentSamplerCount(int EffectId) const;
        bool SetEffectConstantBoolean(int EffectId, const std::string& Name, bool Value, std::string* Error = nullptr);
        bool SetEffectConstantInteger(int EffectId, const std::string& Name, int Value, std::string* Error = nullptr);
        bool SetEffectConstantFloat(int EffectId, const std::string& Name, float Value, std::string* Error = nullptr);
        bool SetEffectConstantVector(int EffectId, const std::string& Name, const std::array<float, 4>& Value,
                                     std::string* Error = nullptr);
        bool SetEffectConstantMatrix(int EffectId, const std::string& Name, const std::array<float, 16>& Value,
                                     std::string* Error = nullptr);
        bool SetEffectTechnique(int EffectId, const std::string& Name, std::string* Error = nullptr);
        bool SetEffectTranspose(int EffectId, int Flag, std::string* Error = nullptr);
        [[nodiscard]] std::string EffectTechniqueName(int EffectId) const;
        [[nodiscard]] bool EffectTransposeEnabled(int EffectId) const;
        [[nodiscard]] bool EffectParameters(std::vector<EffectParameterInfo>& Output, int EffectId,
                                            std::string* Error = nullptr) const;
        [[nodiscard]] const std::vector<std::string>& EffectErrors() const;
        void PushEffectUniformData(SDL_GPUCommandBuffer* CommandBuffer, int EffectId,
                                   const GpuVertexUniforms& VertexUniforms,
                                   const GpuFragmentUniforms& FragmentUniforms) const;
        [[nodiscard]] SDL_GPUGraphicsPipeline* EffectPipeline(int EffectId, bool Transparent, bool AlphaDepthWrite,
                                                              bool Additive, bool Wireframe, bool DepthTest,
                                                              bool DepthWrite, bool StencilTest = false);
        [[nodiscard]] SDL_GPUGraphicsPipeline* SurfaceGhostPipeline(int Mode, bool Wireframe, bool DepthWrite,
                                                                    bool DepthTest = true, bool StencilTest = false);
        [[nodiscard]] SDL_GPUGraphicsPipeline* SurfaceOpaquePipeline(bool Wireframe, bool DepthWrite);
        [[nodiscard]] SDL_GPUGraphicsPipeline* SurfacePipeline(bool Transparent, bool AlphaDepthWrite, bool Additive,
                                                               bool Wireframe, bool DepthTest, bool DepthWrite,
                                                               bool StencilTest = false);

        // Opaque, back-face culled pipeline for static world-space terrain buffers.
        [[nodiscard]] SDL_GPUGraphicsPipeline* TerrainPipeline(bool Wireframe, bool Simple = false,
                                                               bool OpaqueNoDiscard = false);
        // Depth-only variant for the shadow depth pass.
        [[nodiscard]] SDL_GPUGraphicsPipeline* TerrainDepthPipeline();
        // Opaque pipelines for GPU-resident object meshes, back-face culled unless the object draws both sides.
        [[nodiscard]] SDL_GPUGraphicsPipeline* MeshPipeline(bool Cull, bool Wireframe, bool Simple = false,
                                                            bool OpaqueNoDiscard = false);
        [[nodiscard]] SDL_GPUGraphicsPipeline* ReflectionMaskPipeline();
        [[nodiscard]] SDL_GPUGraphicsPipeline* ShadowDepthPipeline();
        [[nodiscard]] SDL_GPUGraphicsPipeline* ShadowNearCapPipeline();
        [[nodiscard]] SDL_GPUGraphicsPipeline* ShadowVolumePipeline();
        [[nodiscard]] SDL_GPUGraphicsPipeline* ShadowOverlayPipeline();

        [[nodiscard]] bool SupportsStencil() const
        {
            return GpuStencilSupported_;
        }

        [[nodiscard]] bool EnsureStencilPipelines();
        [[nodiscard]] SDL_GPUSampler* SurfaceSampler(int AddressMode, bool Filter, int MipMode) const;

        // --- Transfer & VR pipeline factories (caller owns returned pipeline) ---

        [[nodiscard]] SDL_GPUGraphicsPipeline* CreateTransferPipeline(SDL_GPUTextureFormat Format);
        [[nodiscard]] SDL_GPUGraphicsPipeline* CreateTransferArrayPipeline(SDL_GPUTextureFormat DstFormat,
                                                                           bool Subsampled = false);
        [[nodiscard]] SDL_GPUGraphicsPipeline* CreateSpaceWarpPipeline(SpaceWarpShaderKind Kind,
                                                                       SDL_GPUTextureFormat MotionFormat,
                                                                       SDL_GPUTextureFormat DepthFormat,
                                                                       Uint8 ViewMask = 0x3, bool DoubleSided = false,
                                                                       bool Clockwise = false,
                                                                       bool EnableFoveation = false);

        // --- Drawing helpers ---

        void SetDrawColorInt(int Packed);

        // --- Mutable accessors (transitional compatibility) ---

        SDL_Renderer*& Renderer();
        SDL_GPUDevice*& GpuDevice();
        SDL_GPUGraphicsPipeline*& GpuPipeline();
        SDL_GPUGraphicsPipeline* GpuPipelineAlphaWrite();
        SDL_GPUGraphicsPipeline* GpuPipelineTransparent();
        SDL_GPUGraphicsPipeline* GpuPipelineAdditive();
        SDL_GPUGraphicsPipeline* GpuPipelineWireframe();
        SDL_GPUGraphicsPipeline* GpuPipelineAlphaWriteWireframe();
        SDL_GPUGraphicsPipeline* GpuPipelineTransparentWireframe();
        SDL_GPUGraphicsPipeline* GpuPipelineAdditiveWireframe();
        SDL_GPUSampler*& GpuSampler();
        SDL_GPUSampler*& GpuSamplerNearest();
        SDL_GPUBuffer*& GpuVertexBuffer();
        SDL_GPUTransferBuffer*& GpuTransferBuffer();
        SDL_GPUTexture*& GpuDepthTexture(int Index = 0);
        [[nodiscard]] SDL_GPUTexture* GpuDepthTextureForPass(int Index, bool NeedsStore) const;
        [[nodiscard]] SDL_GPUTexture* ResolveDepthTargetForPass(SDL_GPUTexture* Depth, Uint32 Width, Uint32 Height,
                                                                bool NeedsStore);
        [[nodiscard]] bool IsTransientDepthTexture(int Index = 0) const
        {
            return Index >= 0 && Index <= 1 && GpuDepthIsTransient_[Index];
        }

        [[nodiscard]] SDL_GPUTexture* GpuCaptureTexture() const
        {
            return GpuCaptureTexture_;
        }

        [[nodiscard]] SDL_GPUTexture* GpuFinalColorTexture() const
        {
            return GpuFinalColorTexture_;
        }

        [[nodiscard]] Uint32 GpuCaptureWidth() const
        {
            return GpuCaptureWidth_;
        }

        [[nodiscard]] Uint32 GpuCaptureHeight() const
        {
            return GpuCaptureHeight_;
        }

        [[nodiscard]] SDL_GPUTextureFormat GpuCaptureFormat() const
        {
            return GpuCaptureFormat_;
        }

        SDL_GPUTextureFormat& GpuDepthFormat();
        Uint32& GpuDepthWidth(int Index = 0);
        Uint32& GpuDepthHeight(int Index = 0);
        Uint32& GpuVertexCapacity();
        SDL_Texture*& WhiteTexture();
        SDL_GPUTexture*& WhiteGpuTexture();
        SDL_GPUTexture*& WhiteCubeGpuTexture();

      private:
        friend class VrPresenter;

        static constexpr Uint32 TimingSlots = 4;
        static constexpr Uint32 MaxTimedPasses = 32;

        struct TimedFrame
        {
            SDL_GPUFence* Fence = nullptr;
            double CpuWorkMs = 0.0;
            bool Discard = false;
            int DynamicSlot = -1;
            Uint32 PassCount = 0;
            Uint32 PassOverflow = 0;
            std::array<std::array<char, GpuPassTiming::MaxNameLength>, MaxTimedPasses> PassNames{};
        };

        // Uploads Areas of an RGBA32 surface into the same areas of Texture, optionally regenerating mips.
        [[nodiscard]] bool UploadRgbaAreas(SDL_GPUTexture* Texture, SDL_Surface* Rgba, std::span<const SDL_Rect> Areas,
                                           bool GenerateMipmaps, SDL_GPUCommandBuffer* ExternalCmd = nullptr);
        [[nodiscard]] SDL_GPUTransferBuffer* EnsureTextureUploadTransfer(Uint32 Bytes);
        void WaitForDynamicSlot(int Slot);

        struct EffectParameter
        {
            std::string Name;
            EffectParameterKind Kind = EffectParameterKind::Opaque;
            Uint32 Offset = 0;
            Uint32 Size = 0;
            bool RowMajor = false;
            bool Automatic = false;
            bool Manual = false;
        };

        struct EffectStage
        {
            // Both forms are loaded because LOAD EFFECT may run before the GPU device exists.
            std::vector<Uint8> Bytecode;
            std::string EntryPoint;
            std::vector<Uint8> Msl;
            std::string MslEntryPoint;
            Uint32 SamplerCount = 0;
            Uint32 UniformBufferCount = 0;
            std::vector<Uint8> UniformData;
            std::vector<EffectParameter> Parameters;
        };

        struct EffectTechnique
        {
            EffectStage Vertex;
            EffectStage Fragment;
            SDL_GPUShader* VertexShader = nullptr;
            SDL_GPUShader* FragmentShader = nullptr;
            std::array<SDL_GPUGraphicsPipeline*, 64> Pipelines{};
        };

        struct EffectResource
        {
            std::string ManifestPath;
            std::unordered_map<std::string, EffectTechnique> Techniques;
            std::string CurrentTechnique = "default";
            int TextureFlag = 0;
            int DoNotGenerateExtraData = 0;
            bool Transpose = false;
            bool PipelineFailureReported = false;
        };

        enum class ShaderSlot : std::uint8_t
        {
            VsTri,
            VsMesh,
            VsMeshSimple,
            VsShadow,
            FsFull,
            FsOpaque,
            FsSimple,
            FsSimpleOpaque,
            FsShadow,
            VsTriMultiview,
            VsMeshMultiview,
            VsMeshSimpleMultiview,
            VsShadowMultiview,
            FsFullMultiview,
            FsOpaqueMultiview,
            FsSimpleMultiview,
            FsSimpleOpaqueMultiview,
            FsShadowMultiview,
            Count,
        };

        // --- Private GPU helpers ---

        [[nodiscard]] static std::vector<Uint8> LoadFileBytes(const std::string& Path);
        [[nodiscard]] SDL_GPUShader* CreateEngineShader(std::string_view Name, SDL_GPUShaderStage Stage,
                                                        Uint32 NumSamplers, Uint32 NumUniformBuffers,
                                                        std::string_view EntryPoint = {});
        [[nodiscard]] SDL_GPUShader* EngineShader(ShaderSlot Slot);
        [[nodiscard]] SDL_GPUShaderFormat NativeShaderFormat() const;
        [[nodiscard]] SDL_GPUShader* CreateGpuShader(const EffectStage& EffectStageValue, SDL_GPUShaderStage Stage);
        [[nodiscard]] SDL_GPUGraphicsPipeline* CreateEffectPipelineVariant(SDL_GPUShader* VertexShader,
                                                                           SDL_GPUShader* FragmentShader, int Blend,
                                                                           bool Wireframe, bool DepthTest,
                                                                           bool DepthWrite, bool StencilTest);
        bool LoadEffectResource(const std::string& Path, int EffectId, int TextureFlag, int DoNotGenerateExtraData,
                                bool Internal, std::string* Error = nullptr);
        bool SetEffectConstant(int EffectId, const std::string& Name, EffectParameterKind Kind, const void* Data,
                               std::size_t Size, std::string* Error = nullptr);
        void ReleaseEffectPipelines(EffectResource& Effect);
        void ReleaseGpuPipelineResources();
        void ReleaseTimingResources();
        void ReleaseDynamicBuffers();

        EngineKernel& Kernel_;
        GpuCapabilities Capabilities_{};
        std::string PipelineCachePath_;
        std::size_t LastSavedPipelineCacheSize_ = 0;

        SDL_Renderer* Renderer_ = nullptr;
        SDL_GPUDevice* GpuDevice_ = nullptr;
        SDL_GPUGraphicsPipeline* GpuPipeline_ = nullptr;
        SDL_GPUGraphicsPipeline* FinalColorTransferPipeline_ = nullptr;
        std::array<SDL_GPUShader*, static_cast<std::size_t>(ShaderSlot::Count)> EngineShaders_{};
        std::unordered_map<PipelineKey, SDL_GPUGraphicsPipeline*, PipelineKeyHash> Pipelines_;
        SDL_GPUSampler* GpuSampler_ = nullptr;
        SDL_GPUSampler* GpuSamplerNearest_ = nullptr;
        std::array<SDL_GPUSampler*, 18> GpuSurfaceSamplers_{};
        SDL_GPUBuffer* GpuVertexBuffer_ = nullptr;
        SDL_GPUTransferBuffer* GpuTransferBuffer_ = nullptr;
        Uint32 GpuVertexBufferBytes_ = 0;
        Uint32 GpuVertexCapacity_ = 0;
        SDL_GPUTransferBuffer* TextureUploadTransfer_ = nullptr;
        Uint32 TextureUploadTransferCapacity_ = 0;

        // 4-slot persistent mapped dynamic buffer ring (VERTEX | INDEX) for zero-copy per-frame uploads.
        std::array<SDL_GPUBuffer*, TimingSlots> DynamicBuffers_{};
        std::array<std::byte*, TimingSlots> DynamicMapped_{};
        std::array<Uint32, TimingSlots> DynamicCapacities_{};
        Uint32 NextDynamicSlot_ = 0;
        int ActiveDynamicSlot_ = -1;

        // Default transient (memoryless when supported) + lazy storable depth-stencil targets.
        SDL_GPUTexture* GpuDepthTexture_[2] = {nullptr, nullptr};
        Uint32 GpuDepthWidth_[2] = {0, 0};
        Uint32 GpuDepthHeight_[2] = {0, 0};
        bool GpuDepthIsTransient_[2] = {false, false};
        SDL_GPUTexture* GpuStorableDepthTexture_[2] = {nullptr, nullptr};
        Uint32 GpuStorableDepthWidth_[2] = {0, 0};
        Uint32 GpuStorableDepthHeight_[2] = {0, 0};

        SDL_GPUTexture* GpuCaptureTexture_ = nullptr;
        SDL_GPUTexture* GpuFinalColorTexture_ = nullptr;
        SDL_GPUTextureFormat GpuCaptureFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
        Uint32 GpuCaptureWidth_ = 0;
        Uint32 GpuCaptureHeight_ = 0;
        SDL_GPUTextureFormat GpuColorFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
        SDL_GPUTextureFormat GpuDepthFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
        bool GpuStencilSupported_ = false;
        SDL_Texture* WhiteTexture_ = nullptr;
        SDL_GPUTexture* WhiteGpuTexture_ = nullptr;
        SDL_GPUTexture* WhiteCubeGpuTexture_ = nullptr;
        std::unordered_map<int, EffectResource> Effects_;
        std::vector<std::string> EffectErrors_;
        mutable std::vector<Uint8> EffectUniformScratch_;

        // 4-slot fence pacing & GPU timing ring.
        std::array<TimedFrame, TimingSlots> TimedFrames_{};
        std::array<GpuPassTiming, MaxTimedPasses> LastPassTimings_{};
        Uint32 LastPassCount_ = 0;
        Uint32 TimingHead_ = 0;
        Uint32 TimingCount_ = 0;
        Uint32 TimedSlot_ = 0;
        bool CollectPasses_ = false;
        SDL_GPUCommandBuffer* TimedCommands_ = nullptr;
        SDL_GPUTimestampQueryPool* TimestampPool_ = nullptr;
    };

} // namespace dbc
