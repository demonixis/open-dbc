#include "graphics_device_system.hpp"
#include "../engine_types.hpp"
#include "core_system.hpp"
#include "engine_kernel.hpp"
#include "gpu_command_buffer.hpp"
#include "image_store.hpp"
#include "log.hpp"
#include "object_manager.hpp"
#include "path_utf8.hpp"
#include "terrain_mesh.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>

#include <nlohmann/json.hpp>

namespace dbc
{
    namespace
    {
        constexpr std::size_t KMaxPipelineCacheBytes = 64u * 1024u * 1024u;

        bool IsSrgbFormat(SDL_GPUTextureFormat Format)
        {
            return Format == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB ||
                   Format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB;
        }

        bool ContainsLegacyShaderAssembly(const std::filesystem::path& Path)
        {
            std::error_code Error;
            const std::uintmax_t Size = std::filesystem::file_size(Path, Error);
            if (Error || Size > 1024 * 1024)
                return false;
            std::ifstream Source(Path, std::ios::binary);
            if (!Source)
                return false;
            std::string Text(std::istreambuf_iterator<char>(Source), {});
            std::transform(Text.begin(), Text.end(), Text.begin(),
                           [](unsigned char Character) { return static_cast<char>(std::tolower(Character)); });
            return Text.find("vs.1.") != std::string::npos || Text.find("ps.1.") != std::string::npos ||
                   Text.find("vertexshader = asm") != std::string::npos ||
                   Text.find("pixelshader = asm") != std::string::npos;
        }
    } // namespace

    // -----------------------------------------------------------------------
    // Lifecycle
    // -----------------------------------------------------------------------

    GraphicsDeviceSystem::GraphicsDeviceSystem(EngineKernel& Kernel) : Kernel_(Kernel) {}

    GraphicsDeviceSystem::~GraphicsDeviceSystem()
    {
        // GPU resources are released by DestroyGpuBackend() before kernel destruction.
        Renderer_ = nullptr;
        GpuDevice_ = nullptr;
        GpuPipeline_ = nullptr;
        FinalColorTransferPipeline_ = nullptr;
        EngineShaders_.fill(nullptr);
        Pipelines_.clear();
        GpuSampler_ = nullptr;
        GpuSamplerNearest_ = nullptr;
        GpuSurfaceSamplers_.fill(nullptr);
        GpuVertexBuffer_ = nullptr;
        GpuTransferBuffer_ = nullptr;
        TextureUploadTransfer_ = nullptr;
        DynamicBuffers_.fill(nullptr);
        DynamicMapped_.fill(nullptr);
        DynamicCapacities_.fill(0);
        GpuDepthTexture_[0] = nullptr;
        GpuDepthTexture_[1] = nullptr;
        GpuStorableDepthTexture_[0] = nullptr;
        GpuStorableDepthTexture_[1] = nullptr;
        GpuCaptureTexture_ = nullptr;
        GpuFinalColorTexture_ = nullptr;
        WhiteTexture_ = nullptr;
        WhiteGpuTexture_ = nullptr;
        WhiteCubeGpuTexture_ = nullptr;
        TimestampPool_ = nullptr;
    }

    // -----------------------------------------------------------------------
    // Device properties, capabilities, Vulkan pipeline cache & GPU timing
    // -----------------------------------------------------------------------

    bool GraphicsDeviceSystem::ConfigureDeviceProperties(SDL_PropertiesID Props, const char* Driver, bool DebugMode,
                                                         std::span<const std::byte> PipelineCache)
    {
        if (Props == 0 || !Driver || Driver[0] == '\0')
            return false;
        const bool IsMetal = SDL_strcmp(Driver, "metal") == 0;
        const bool IsVulkan = SDL_strcmp(Driver, "vulkan") == 0;
        const char* ShaderFormatProp = IsMetal ? SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN
                                               : SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN;
        bool Ok = SDL_SetStringProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, Driver) &&
                  SDL_SetBooleanProperty(Props, ShaderFormatProp, true) &&
                  SDL_SetBooleanProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, DebugMode) &&
                  SDL_SetBooleanProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_BINDLESS_BOOLEAN, false) &&
                  SDL_SetBooleanProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_RAYTRACING_BOOLEAN, false) &&
                  SDL_SetBooleanProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN, false);
        if (Ok && IsVulkan && !PipelineCache.empty())
        {
            Ok = SDL_SetPointerProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_PIPELINE_CACHE_DATA_POINTER,
                                        const_cast<std::byte*>(PipelineCache.data())) &&
                 SDL_SetNumberProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_PIPELINE_CACHE_SIZE_NUMBER,
                                       static_cast<Sint64>(PipelineCache.size()));
        }
        return Ok;
    }

    std::string GraphicsDeviceSystem::DefaultPipelineCachePath()
    {
        char* Pref = SDL_GetPrefPath("OpenDBC", "cache");
        if (!Pref)
            return {};
        std::string Path(Pref);
        SDL_free(Pref);
        Path += "vulkan_pipeline_cache.bin";
        return Path;
    }

    std::vector<std::byte> GraphicsDeviceSystem::LoadPipelineCacheData(const std::string& Path)
    {
        const std::string Resolved = Path.empty() ? DefaultPipelineCachePath() : Path;
        if (Resolved.empty())
            return {};
        std::size_t Size = 0;
        void* Raw = SDL_LoadFile(Resolved.c_str(), &Size);
        if (!Raw)
            return {};
        std::vector<std::byte> Bytes;
        if (Size > 0 && Size <= KMaxPipelineCacheBytes)
        {
            const auto* Begin = static_cast<const std::byte*>(Raw);
            Bytes.assign(Begin, Begin + Size);
        }
        SDL_free(Raw);
        return Bytes;
    }

    void GraphicsDeviceSystem::SetPipelineCachePath(std::string Path)
    {
        PipelineCachePath_ = std::move(Path);
        LastSavedPipelineCacheSize_ = 0;
    }

    bool GraphicsDeviceSystem::SavePipelineCache()
    {
        if (!GpuDevice_ || !Capabilities_.PipelineCache)
            return false;
        const std::string TargetPath = PipelineCachePath_.empty() ? DefaultPipelineCachePath() : PipelineCachePath_;
        if (TargetPath.empty())
            return false;
        std::size_t Size = 0;
        void* Data = SDL_GetGPUPipelineCacheData(GpuDevice_, &Size);
        if (!Data)
            return false;
        if (Size == 0 || Size > KMaxPipelineCacheBytes || Size == LastSavedPipelineCacheSize_)
        {
            SDL_free(Data);
            return Size > 0 && Size == LastSavedPipelineCacheSize_;
        }
        const std::string TempPath = TargetPath + ".tmp";
        const bool Saved =
            SDL_SaveFile(TempPath.c_str(), Data, Size) && SDL_RenamePath(TempPath.c_str(), TargetPath.c_str());
        SDL_free(Data);
        if (!Saved)
        {
            SDL_RemovePath(TempPath.c_str());
            DBC_LOG_WARN("Cannot save GPU pipeline cache to {}: {}", TargetPath, SDL_GetError());
            return false;
        }
        LastSavedPipelineCacheSize_ = Size;
        return true;
    }

    void GraphicsDeviceSystem::QueryCapabilities()
    {
        Capabilities_ = {};
        if (!GpuDevice_)
            return;
        const char* Driver = SDL_GetGPUDeviceDriver(GpuDevice_);
        Capabilities_.IsMetalDriver = Driver != nullptr && SDL_strcmp(Driver, "metal") == 0;
        Capabilities_.IsVulkanDriver = Driver != nullptr && SDL_strcmp(Driver, "vulkan") == 0;
        const SDL_PropertiesID Props = SDL_GetGPUDeviceProperties(GpuDevice_);
        if (Props != 0)
        {
            Capabilities_.TransientTextures =
                SDL_GetBooleanProperty(Props, SDL_PROP_GPU_DEVICE_CAP_TRANSIENT_TEXTURES_BOOLEAN, false);
            Capabilities_.PipelineCache =
                SDL_GetBooleanProperty(Props, SDL_PROP_GPU_DEVICE_CAP_PIPELINE_CACHE_BOOLEAN, false);
            Capabilities_.PersistentMappedBuffers =
                SDL_GetBooleanProperty(Props, SDL_PROP_GPU_DEVICE_CAP_PERSISTENT_MAPPED_BUFFERS_BOOLEAN, false);
            Capabilities_.CommandBufferTiming =
                SDL_GetBooleanProperty(Props, SDL_PROP_GPU_DEVICE_CAP_COMMAND_BUFFER_TIMING_BOOLEAN, false);
            Capabilities_.TimestampQueries =
                SDL_GetBooleanProperty(Props, SDL_PROP_GPU_DEVICE_CAP_TIMESTAMP_QUERIES_BOOLEAN, false);
            Capabilities_.MultiviewMsaa =
                SDL_GetBooleanProperty(Props, SDL_PROP_GPU_DEVICE_CAP_MULTIVIEW_MSAA_BOOLEAN, false);
            const Sint64 MaxViews =
                SDL_GetNumberProperty(Props, SDL_PROP_GPU_DEVICE_CAP_MULTIVIEW_MAX_VIEWS_NUMBER, 0);
            Capabilities_.MultiviewMaxViews = MaxViews > 0 ? static_cast<Uint32>(MaxViews) : 0u;
            const Sint64 MaxViewports = SDL_GetNumberProperty(Props, SDL_PROP_GPU_DEVICE_CAP_MAX_VIEWPORTS_NUMBER, 1);
            Capabilities_.MaxViewports = MaxViewports > 0 ? static_cast<Uint32>(MaxViewports) : 1u;
        }
        Capabilities_.FoveationSupported = SDL_GetGPUFoveationCapabilities(GpuDevice_, &Capabilities_.Foveation);
    }

    bool GraphicsDeviceSystem::SupportsMultiview() const
    {
        if (!GpuDevice_ || Capabilities_.MultiviewMaxViews < 2)
            return false;
        constexpr auto SupportedFormats = SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL;
        return (SDL_GetGPUShaderFormats(GpuDevice_) & SupportedFormats) != 0;
    }

    bool GraphicsDeviceSystem::SupportsMultiviewMsaa() const
    {
        return SupportsMultiview() && Capabilities_.MultiviewMsaa;
    }

    bool GraphicsDeviceSystem::SetSwapchainPretransformAllowed(SDL_Window* Window, bool Allow)
    {
#if defined(SDL_GPU_HAS_SWAPCHAIN_PRETRANSFORM)
        if (!Window)
            return false;
        const SDL_PropertiesID Props = SDL_GetWindowProperties(Window);
        return Props != 0 && SDL_SetBooleanProperty(Props, SDL_PROP_GPU_SWAPCHAIN_ALLOW_PRETRANSFORM_BOOLEAN, Allow);
#else
        (void)Window;
        (void)Allow;
        return false;
#endif
    }

    SDL_GPUSwapchainTransform GraphicsDeviceSystem::SwapchainTransform(SDL_Window* Window) const
    {
#if defined(SDL_GPU_HAS_SWAPCHAIN_PRETRANSFORM)
        if (!GpuDevice_ || !Window)
            return SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY;
        return SDL_GetGPUSwapchainTransform(GpuDevice_, Window);
#else
        (void)Window;
        return SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY;
#endif
    }

    void GraphicsDeviceSystem::BeginFrameTiming(SDL_GPUCommandBuffer* Commands, bool CollectPasses)
    {
        if (!GpuDevice_ || !Commands || !Capabilities_.CommandBufferTiming || TimedCommands_ != nullptr)
            return;
        while (TimingCount_ > 0 && TimedFrames_[TimingHead_].Discard &&
               SDL_QueryGPUFence(GpuDevice_, TimedFrames_[TimingHead_].Fence))
        {
            (void)PollFrameGpuTimeMs();
        }
        if (TimingCount_ == TimingSlots)
            return;
        if (!SDL_SetGPUCommandBufferTimingEnabled(Commands, true))
        {
            Capabilities_.CommandBufferTiming = false;
            return;
        }
        const Uint32 Slot = (TimingHead_ + TimingCount_) % TimingSlots;
        TimedFrames_[Slot].Discard = false;
        TimedFrames_[Slot].PassCount = 0;
        TimedFrames_[Slot].PassOverflow = 0;
        TimedFrames_[Slot].DynamicSlot = -1;
        if (CollectPasses && Capabilities_.TimestampQueries && !TimestampPool_)
        {
            TimestampPool_ = SDL_CreateGPUTimestampQueryPool(GpuDevice_, TimingSlots * MaxTimedPasses * 2u);
            if (!TimestampPool_)
                Capabilities_.TimestampQueries = false;
        }
        CollectPasses_ = CollectPasses && TimestampPool_ != nullptr;
        if (CollectPasses_)
            SDL_ResetGPUTimestampQueryPool(Commands, TimestampPool_, Slot * MaxTimedPasses * 2u, MaxTimedPasses * 2u);
        TimedSlot_ = Slot;
        TimedCommands_ = Commands;
    }

    void GraphicsDeviceSystem::BeginPassTiming(SDL_GPUCommandBuffer* Commands, std::string_view PassName)
    {
        if (!CollectPasses_ || !TimestampPool_ || !Commands || Commands != TimedCommands_)
            return;
        TimedFrame& Frame = TimedFrames_[TimedSlot_];
        if (Frame.PassCount >= MaxTimedPasses)
        {
            ++Frame.PassOverflow;
            return;
        }
        auto& Dst = Frame.PassNames[Frame.PassCount];
        const std::size_t Length = std::min(PassName.size(), Dst.size() - 1);
        std::memcpy(Dst.data(), PassName.data(), Length);
        Dst[Length] = '\0';
        const Uint32 BaseQuery = (TimedSlot_ * MaxTimedPasses + Frame.PassCount) * 2u;
        SDL_SetGPUNextPassTimestamps(Commands, TimestampPool_, BaseQuery, BaseQuery + 1u);
        ++Frame.PassCount;
    }

    void GraphicsDeviceSystem::CancelPassTiming(SDL_GPUCommandBuffer* Commands)
    {
        if (!CollectPasses_ || !TimestampPool_ || !Commands || Commands != TimedCommands_)
            return;
        TimedFrame& Frame = TimedFrames_[TimedSlot_];
        if (Frame.PassOverflow > 0)
        {
            --Frame.PassOverflow;
            return;
        }
        SDL_SetGPUNextPassTimestamps(Commands, nullptr, 0, 0);
        if (Frame.PassCount > 0)
            --Frame.PassCount;
        SDL_ResetGPUTimestampQueryPool(Commands, TimestampPool_, (TimedSlot_ * MaxTimedPasses + Frame.PassCount) * 2u,
                                       2u);
    }

    void GraphicsDeviceSystem::CancelFrameTiming(SDL_GPUCommandBuffer* Commands)
    {
        if (Commands && Commands == TimedCommands_)
        {
            TimedFrames_[TimedSlot_].PassCount = 0;
            TimedFrames_[TimedSlot_].DynamicSlot = -1;
            TimedCommands_ = nullptr;
            CollectPasses_ = false;
        }
        ActiveDynamicSlot_ = -1;
    }

    bool GraphicsDeviceSystem::SubmitFrame(GpuCommandBuffer& Commands, double CpuMs, bool TrackInFlight)
    {
        if (!Commands.Get())
            return false;
        const bool IsTimed = Commands.Get() == TimedCommands_;
        const int DynamicSlot = ActiveDynamicSlot_;
        ActiveDynamicSlot_ = -1;

        while (TimingCount_ > 0 && TimedFrames_[TimingHead_].Discard &&
               SDL_QueryGPUFence(GpuDevice_, TimedFrames_[TimingHead_].Fence))
        {
            (void)PollFrameGpuTimeMs();
        }

        const bool NeedsFence = IsTimed || TrackInFlight || DynamicSlot >= 0;
        if (!NeedsFence)
            return Commands.Submit();

        if (!IsTimed && TimingCount_ == TimingSlots)
        {
            // Wait for the oldest slot so dynamic buffers and pacing rings never lose fence tracking.
            if (SDL_GPUFence* Oldest = TimedFrames_[TimingHead_].Fence)
                SDL_WaitForGPUFences(GpuDevice_, true, &Oldest, 1);
            (void)PollFrameGpuTimeMs();
        }

        const Uint32 Slot = IsTimed ? TimedSlot_ : (TimingHead_ + TimingCount_) % TimingSlots;
        if (IsTimed)
        {
            TimedCommands_ = nullptr;
            CollectPasses_ = false;
        }
        SDL_GPUFence* Fence = Commands.SubmitAndAcquireFence();
        if (!Fence)
            return false;
        TimedFrames_[Slot].Fence = Fence;
        TimedFrames_[Slot].CpuWorkMs = CpuMs;
        TimedFrames_[Slot].DynamicSlot = DynamicSlot;
        if (!IsTimed)
        {
            TimedFrames_[Slot].Discard = true;
            TimedFrames_[Slot].PassCount = 0;
            TimedFrames_[Slot].PassOverflow = 0;
        }
        ++TimingCount_;
        return true;
    }

    bool GraphicsDeviceSystem::SubmitFrame(SDL_GPUCommandBuffer* Commands, double CpuMs, bool TrackInFlight)
    {
        if (!Commands)
            return false;
        GpuCommandBuffer Wrapper(Commands);
        const bool Submitted = SubmitFrame(Wrapper, CpuMs, TrackInFlight);
        if (!Submitted)
            Wrapper.Abandon();
        return Submitted;
    }

    void GraphicsDeviceSystem::WaitForInFlightFrames(Uint32 MaxInFlight)
    {
        if (!GpuDevice_ || MaxInFlight == 0)
            return;
        while (TimingCount_ > 0 && TimedFrames_[TimingHead_].Discard &&
               SDL_QueryGPUFence(GpuDevice_, TimedFrames_[TimingHead_].Fence))
        {
            (void)PollFrameGpuTimeMs();
        }
        if (TimingCount_ >= MaxInFlight)
        {
            const Uint32 Slot = (TimingHead_ + TimingCount_ - MaxInFlight) % TimingSlots;
            if (SDL_GPUFence* Fence = TimedFrames_[Slot].Fence)
                SDL_WaitForGPUFences(GpuDevice_, true, &Fence, 1);
            while (TimingCount_ > 0 && TimedFrames_[TimingHead_].Discard &&
                   SDL_QueryGPUFence(GpuDevice_, TimedFrames_[TimingHead_].Fence))
            {
                (void)PollFrameGpuTimeMs();
            }
        }
        if (TimingCount_ == TimingSlots && SDL_QueryGPUFence(GpuDevice_, TimedFrames_[TimingHead_].Fence))
            (void)PollFrameGpuTimeMs();
    }

    std::optional<double> GraphicsDeviceSystem::PollFrameGpuTimeMs(double* OutCpuMs)
    {
        while (TimingCount_ > 0)
        {
            TimedFrame& Frame = TimedFrames_[TimingHead_];
            if (!Frame.Fence || !SDL_QueryGPUFence(GpuDevice_, Frame.Fence))
                return std::nullopt;
            Uint64 StartNs = 0;
            Uint64 EndNs = 0;
            const bool Discarded = Frame.Discard;
            const double Ms =
                (!Discarded && SDL_GetGPUFenceCommandBufferTimeNS(GpuDevice_, Frame.Fence, &StartNs, &EndNs) &&
                 EndNs > StartNs)
                    ? static_cast<double>(EndNs - StartNs) * 1e-6
                    : 0.0;
            if (!Discarded)
                LastPassCount_ = 0;
            if (!Discarded && TimestampPool_ && Frame.PassCount > 0)
            {
                std::array<Uint64, MaxTimedPasses * 2u> Timestamps{};
                const Uint32 FirstQuery = TimingHead_ * MaxTimedPasses * 2u;
                const Uint32 QueryCount = Frame.PassCount * 2u;
                if (SDL_GetGPUTimestampQueryResultsNS(GpuDevice_, TimestampPool_, FirstQuery, QueryCount,
                                                      Timestamps.data()))
                {
                    LastPassCount_ = Frame.PassCount;
                    for (Uint32 I = 0; I < Frame.PassCount; ++I)
                    {
                        LastPassTimings_[I].Name = Frame.PassNames[I];
                        const Uint64 BeginTs = Timestamps[I * 2u];
                        const Uint64 EndTs = Timestamps[I * 2u + 1u];
                        LastPassTimings_[I].DurationMs =
                            EndTs > BeginTs ? static_cast<double>(EndTs - BeginTs) * 1e-6 : 0.0;
                    }
                }
            }
            const double Cpu = Frame.CpuWorkMs;
            SDL_ReleaseGPUFence(GpuDevice_, Frame.Fence);
            Frame.Fence = nullptr;
            Frame.DynamicSlot = -1;
            TimingHead_ = (TimingHead_ + 1) % TimingSlots;
            --TimingCount_;
            if (Discarded)
                continue;
            if (std::isfinite(Ms) && Ms > 0.0)
            {
                if (OutCpuMs)
                    *OutCpuMs = Cpu;
                return Ms;
            }
            return std::nullopt;
        }
        return std::nullopt;
    }

    std::span<const GpuPassTiming> GraphicsDeviceSystem::LastPassTimings() const
    {
        return {LastPassTimings_.data(), LastPassCount_};
    }

    void GraphicsDeviceSystem::ResetFrameTiming()
    {
        for (auto& Frame : TimedFrames_)
            Frame.Discard = true;
        LastPassCount_ = 0;
    }

    void GraphicsDeviceSystem::WaitForDynamicSlot(int Slot)
    {
        if (!GpuDevice_ || Slot < 0)
            return;
        for (Uint32 Offset = 0; Offset < TimingCount_; ++Offset)
        {
            const Uint32 Index = (TimingHead_ + Offset) % TimingSlots;
            if (TimedFrames_[Index].DynamicSlot == Slot && TimedFrames_[Index].Fence)
            {
                SDL_GPUFence* Fence = TimedFrames_[Index].Fence;
                SDL_WaitForGPUFences(GpuDevice_, true, &Fence, 1);
                while (TimingCount_ > 0 && SDL_QueryGPUFence(GpuDevice_, TimedFrames_[TimingHead_].Fence))
                {
                    // Drain discarded fences without throwing away unpolled benchmark timings unless it's this slot.
                    if (!TimedFrames_[TimingHead_].Discard && TimingHead_ != Index)
                        break;
                    if (TimingHead_ == Index)
                    {
                        TimedFrames_[Index].DynamicSlot = -1;
                        if (TimedFrames_[Index].Discard)
                            (void)PollFrameGpuTimeMs();
                        break;
                    }
                    (void)PollFrameGpuTimeMs();
                }
                return;
            }
        }
    }

    void GraphicsDeviceSystem::ReleaseTimingResources()
    {
        if (GpuDevice_)
        {
            for (auto& Frame : TimedFrames_)
            {
                if (Frame.Fence)
                    SDL_ReleaseGPUFence(GpuDevice_, Frame.Fence);
                Frame = {};
            }
            if (TimestampPool_)
            {
                SDL_ReleaseGPUTimestampQueryPool(GpuDevice_, TimestampPool_);
                TimestampPool_ = nullptr;
            }
        }
        LastPassCount_ = 0;
        TimingHead_ = 0;
        TimingCount_ = 0;
        TimedSlot_ = 0;
        CollectPasses_ = false;
        TimedCommands_ = nullptr;
        ActiveDynamicSlot_ = -1;
    }

    void GraphicsDeviceSystem::ReleaseDynamicBuffers()
    {
        if (GpuDevice_)
        {
            for (Uint32 I = 0; I < TimingSlots; ++I)
            {
                if (DynamicBuffers_[I])
                    SDL_ReleaseGPUBuffer(GpuDevice_, DynamicBuffers_[I]);
            }
            if (TextureUploadTransfer_)
                SDL_ReleaseGPUTransferBuffer(GpuDevice_, TextureUploadTransfer_);
        }
        DynamicBuffers_.fill(nullptr);
        DynamicMapped_.fill(nullptr);
        DynamicCapacities_.fill(0);
        NextDynamicSlot_ = 0;
        ActiveDynamicSlot_ = -1;
        TextureUploadTransfer_ = nullptr;
        TextureUploadTransferCapacity_ = 0;
    }

    // -----------------------------------------------------------------------
    // Public methods
    // -----------------------------------------------------------------------

    [[nodiscard]] SDL_GPUTexture* GraphicsDeviceSystem::GetGpuTextureFromSdlTexture(SDL_Texture* Texture)
    {
        if (!Texture)
        {
            return nullptr;
        }
        const SDL_PropertiesID Props = SDL_GetTextureProperties(Texture);
        if (Props == 0)
        {
            return nullptr;
        }
        return static_cast<SDL_GPUTexture*>(
            SDL_GetPointerProperty(Props, SDL_PROP_TEXTURE_GPU_TEXTURE_POINTER, nullptr));
    }

    namespace
    {
        // A full mip chain for the runtime's default texture sampling.
        [[nodiscard]] Uint32 SurfaceMipLevels(int Width, int Height)
        {
            Uint32 Levels = 1;
            for (int Extent = std::max(Width, Height); Extent > 1; Extent >>= 1)
                ++Levels;
            return Levels;
        }

        // RGBA32 surfaces upload as they are; others through a converted copy the guard releases.
        struct RgbaSurface
        {
            SDL_Surface* Source = nullptr;
            SDL_Surface* Value = nullptr;

            explicit RgbaSurface(SDL_Surface* Surface)
                : Source(Surface),
                  Value(Surface->format == SDL_PIXELFORMAT_RGBA32 ? Surface
                                                                  : SDL_ConvertSurface(Surface, SDL_PIXELFORMAT_RGBA32))
            {
            }

            ~RgbaSurface()
            {
                if (Value && Value != Source)
                    SDL_DestroySurface(Value);
            }

            RgbaSurface(const RgbaSurface&) = delete;
            RgbaSurface& operator=(const RgbaSurface&) = delete;
        };
    } // namespace

    SDL_GPUTransferBuffer* GraphicsDeviceSystem::EnsureTextureUploadTransfer(Uint32 Bytes)
    {
        if (!GpuDevice_ || Bytes == 0)
            return nullptr;
        if (TextureUploadTransfer_ && TextureUploadTransferCapacity_ >= Bytes)
            return TextureUploadTransfer_;
        const Uint32 OldCapacity = TextureUploadTransferCapacity_;
        if (TextureUploadTransfer_)
        {
            SDL_ReleaseGPUTransferBuffer(GpuDevice_, TextureUploadTransfer_);
            TextureUploadTransfer_ = nullptr;
            TextureUploadTransferCapacity_ = 0;
        }
        const Uint32 NewCapacity = static_cast<Uint32>(
            std::min<std::uint64_t>(std::max<std::uint64_t>(Bytes, std::uint64_t{OldCapacity} * 2),
                                    std::numeric_limits<Uint32>::max()));
        SDL_GPUTransferBufferCreateInfo TransferInfo{};
        TransferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        TransferInfo.size = NewCapacity;
        TextureUploadTransfer_ = SDL_CreateGPUTransferBuffer(GpuDevice_, &TransferInfo);
        if (TextureUploadTransfer_)
            TextureUploadTransferCapacity_ = NewCapacity;
        return TextureUploadTransfer_;
    }

    [[nodiscard]] bool GraphicsDeviceSystem::UploadRgbaAreas(SDL_GPUTexture* Texture, SDL_Surface* Rgba,
                                                             std::span<const SDL_Rect> Areas, bool GenerateMipmaps,
                                                             SDL_GPUCommandBuffer* ExternalCmd)
    {
        std::uint64_t ByteCount = 0;
        for (const SDL_Rect& Area : Areas)
            ByteCount += static_cast<std::uint64_t>(Area.w) * static_cast<std::uint64_t>(Area.h) * 4;
        if (ByteCount == 0 || ByteCount > std::numeric_limits<Uint32>::max())
            return ByteCount == 0;

        SDL_GPUTransferBuffer* Transfer = EnsureTextureUploadTransfer(static_cast<Uint32>(ByteCount));
        if (!Transfer)
            return false;

        Uint8* Dst = static_cast<Uint8*>(SDL_MapGPUTransferBuffer(GpuDevice_, Transfer, true));
        if (!Dst)
            return false;
        for (const SDL_Rect& Area : Areas)
        {
            const Uint8* Src = static_cast<const Uint8*>(Rgba->pixels) +
                               static_cast<std::size_t>(Area.y) * Rgba->pitch + static_cast<std::size_t>(Area.x) * 4;
            const std::size_t RowBytes = static_cast<std::size_t>(Area.w) * 4;
            if (Area.x == 0 && RowBytes == static_cast<std::size_t>(Rgba->pitch))
            {
                SDL_memcpy(Dst, Src, RowBytes * static_cast<std::size_t>(Area.h));
            }
            else
            {
                for (int Y = 0; Y < Area.h; ++Y)
                    SDL_memcpy(Dst + Y * RowBytes, Src + static_cast<std::size_t>(Y) * Rgba->pitch, RowBytes);
            }
            Dst += RowBytes * static_cast<std::size_t>(Area.h);
        }
        SDL_UnmapGPUTransferBuffer(GpuDevice_, Transfer);

        SDL_GPUCommandBuffer* Cmd = ExternalCmd ? ExternalCmd : SDL_AcquireGPUCommandBuffer(GpuDevice_);
        if (!Cmd)
            return false;
        GpuCommandBuffer Owned(ExternalCmd ? nullptr : Cmd);
        SDL_GPUCopyPass* CopyPass = SDL_BeginGPUCopyPass(Cmd);
        if (!CopyPass)
        {
            Owned.Abandon();
            return false;
        }
        Uint32 Offset = 0;
        for (const SDL_Rect& Area : Areas)
        {
            SDL_GPUTextureTransferInfo SrcInfo{};
            SrcInfo.transfer_buffer = Transfer;
            SrcInfo.offset = Offset;
            SrcInfo.pixels_per_row = static_cast<Uint32>(Area.w);
            SrcInfo.rows_per_layer = static_cast<Uint32>(Area.h);
            SDL_GPUTextureRegion DstRegion{};
            DstRegion.texture = Texture;
            DstRegion.x = static_cast<Uint32>(Area.x);
            DstRegion.y = static_cast<Uint32>(Area.y);
            DstRegion.w = static_cast<Uint32>(Area.w);
            DstRegion.h = static_cast<Uint32>(Area.h);
            DstRegion.d = 1;
            SDL_UploadToGPUTexture(CopyPass, &SrcInfo, &DstRegion, false);
            Offset += static_cast<Uint32>(Area.w) * static_cast<Uint32>(Area.h) * 4;
        }
        SDL_EndGPUCopyPass(CopyPass);
        if (GenerateMipmaps && SurfaceMipLevels(Rgba->w, Rgba->h) > 1)
            SDL_GenerateMipmapsForGPUTexture(Cmd, Texture);
        return ExternalCmd ? true : Owned.Submit();
    }

    [[nodiscard]] SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::CreateTransferPipeline(SDL_GPUTextureFormat Format)
    {
        SDL_GPUShader* Vertex = CreateEngineShader("vr_transfer", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
        SDL_GPUShader* Fragment = CreateEngineShader("vr_transfer", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
        SDL_GPUGraphicsPipeline* Pipeline = nullptr;
        if (Vertex && Fragment)
        {
            SDL_GPUGraphicsPipelineCreateInfo Info{};
            Info.vertex_shader = Vertex;
            Info.fragment_shader = Fragment;
            Info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
            Info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
            Info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
            Info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
            SDL_GPUColorTargetDescription Color{};
            Color.format = Format;
            Info.target_info.color_target_descriptions = &Color;
            Info.target_info.num_color_targets = 1;
            Pipeline = SDL_CreateGPUGraphicsPipeline(GpuDevice_, &Info);
        }
        if (Vertex)
            SDL_ReleaseGPUShader(GpuDevice_, Vertex);
        if (Fragment)
            SDL_ReleaseGPUShader(GpuDevice_, Fragment);
        return Pipeline;
    }

    [[nodiscard]] SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::CreateTransferArrayPipeline(
        SDL_GPUTextureFormat DstFormat, bool Subsampled)
    {
        if (!GpuDevice_ || DstFormat == SDL_GPU_TEXTUREFORMAT_INVALID)
            return nullptr;
        SDL_GPUShader* Vertex = CreateEngineShader("vr_transfer_array", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
        SDL_GPUShader* Fragment = CreateEngineShader("vr_transfer_array", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
        SDL_GPUGraphicsPipeline* Pipeline = nullptr;
        if (Vertex && Fragment)
        {
            SDL_GPUGraphicsPipelineCreateInfo Info{};
            Info.vertex_shader = Vertex;
            Info.fragment_shader = Fragment;
            Info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
            Info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
            Info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
            Info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
            SDL_GPUColorTargetDescription Color{};
            Color.format = DstFormat;
            Info.target_info.color_target_descriptions = &Color;
            Info.target_info.num_color_targets = 1;
            SDL_PropertiesID Props = 0;
            if (Subsampled)
            {
                Props = SDL_CreateProperties();
                if (!Props ||
                    !SDL_SetNumberProperty(
                        Props, SDL_PROP_GPU_GRAPHICSPIPELINE_CREATE_FRAGMENT_SUBSAMPLED_SAMPLER_MASK_NUMBER, 1))
                {
                    if (Props)
                        SDL_DestroyProperties(Props);
                    SDL_ReleaseGPUShader(GpuDevice_, Vertex);
                    SDL_ReleaseGPUShader(GpuDevice_, Fragment);
                    return nullptr;
                }
                Info.props = Props;
            }
            Pipeline = SDL_CreateGPUGraphicsPipeline(GpuDevice_, &Info);
            if (Props)
                SDL_DestroyProperties(Props);
        }
        if (Vertex)
            SDL_ReleaseGPUShader(GpuDevice_, Vertex);
        if (Fragment)
            SDL_ReleaseGPUShader(GpuDevice_, Fragment);
        return Pipeline;
    }

    [[nodiscard]] SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::CreateSpaceWarpPipeline(
        SpaceWarpShaderKind Kind, SDL_GPUTextureFormat MotionFormat, SDL_GPUTextureFormat DepthFormat, Uint8 ViewMask,
        bool DoubleSided, bool Clockwise, bool EnableFoveation)
    {
        if (!GpuDevice_ || MotionFormat == SDL_GPU_TEXTUREFORMAT_INVALID ||
            DepthFormat == SDL_GPU_TEXTUREFORMAT_INVALID)
            return nullptr;
        const char* VertexStem = "vr_spacewarp";
        const char* VertexEntry = "VSMain";
        if (Kind == SpaceWarpShaderKind::Mesh)
        {
            VertexStem = "vr_spacewarp_mesh";
            VertexEntry = "VSMesh";
        }
        else if (Kind == SpaceWarpShaderKind::Sky)
        {
            VertexStem = "vr_spacewarp_sky";
            VertexEntry = "VSSky";
        }
        SDL_GPUShader* Vertex = CreateEngineShader(VertexStem, SDL_GPU_SHADERSTAGE_VERTEX, 0, 1, VertexEntry);
        SDL_GPUShader* Fragment = CreateEngineShader("vr_spacewarp", SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0);
        SDL_GPUGraphicsPipeline* Pipeline = nullptr;
        if (Vertex && Fragment)
        {
            SDL_GPUGraphicsPipelineCreateInfo Info{};
            Info.vertex_shader = Vertex;
            Info.fragment_shader = Fragment;
            Info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
            Info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
            Info.rasterizer_state.cull_mode =
                (Kind == SpaceWarpShaderKind::Sky || DoubleSided) ? SDL_GPU_CULLMODE_NONE : SDL_GPU_CULLMODE_BACK;
            Info.rasterizer_state.front_face =
                Clockwise ? SDL_GPU_FRONTFACE_CLOCKWISE : SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
            Info.rasterizer_state.enable_depth_clip = true;
            Info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
            Info.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
            Info.depth_stencil_state.enable_depth_test = true;
            Info.depth_stencil_state.enable_depth_write = Kind != SpaceWarpShaderKind::Sky;

            SDL_GPUVertexBufferDescription Buffers[2]{};
            SDL_GPUVertexAttribute Attributes[7]{};
            if (Kind == SpaceWarpShaderKind::Cpu)
            {
                Buffers[0].slot = 0;
                Buffers[0].pitch = sizeof(float) * 6;
                Buffers[0].input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
                Attributes[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, 0};
                Attributes[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, sizeof(float) * 3};
                Info.vertex_input_state.vertex_buffer_descriptions = Buffers;
                Info.vertex_input_state.num_vertex_buffers = 1;
                Info.vertex_input_state.vertex_attributes = Attributes;
                Info.vertex_input_state.num_vertex_attributes = 2;
            }
            else if (Kind == SpaceWarpShaderKind::Terrain)
            {
                Buffers[0].slot = 0;
                Buffers[0].pitch = sizeof(TerrainVertex);
                Buffers[0].input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
                Attributes[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(TerrainVertex, Position)};
                Attributes[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(TerrainVertex, Position)};
                Info.vertex_input_state.vertex_buffer_descriptions = Buffers;
                Info.vertex_input_state.num_vertex_buffers = 1;
                Info.vertex_input_state.vertex_attributes = Attributes;
                Info.vertex_input_state.num_vertex_attributes = 2;
            }
            else if (Kind == SpaceWarpShaderKind::Mesh)
            {
                Buffers[0].slot = 0;
                Buffers[0].pitch = sizeof(GpuMeshVertex);
                Buffers[0].input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
                Buffers[1].slot = 1;
                Buffers[1].pitch = 96; // GpuWarpMeshInstance: 6 float4 rows
                Buffers[1].input_rate = SDL_GPU_VERTEXINPUTRATE_INSTANCE;
                Attributes[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(GpuMeshVertex, Position)};
                for (Uint32 Row = 0; Row < 6; ++Row)
                    Attributes[1 + Row] = {1 + Row, 1, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, Row * 16u};
                Info.vertex_input_state.vertex_buffer_descriptions = Buffers;
                Info.vertex_input_state.num_vertex_buffers = 2;
                Info.vertex_input_state.vertex_attributes = Attributes;
                Info.vertex_input_state.num_vertex_attributes = 7;
            }

            SDL_GPUColorTargetDescription Color{};
            Color.format = MotionFormat;
            Info.target_info.color_target_descriptions = &Color;
            Info.target_info.num_color_targets = 1;
            Info.target_info.has_depth_stencil_target = true;
            Info.target_info.depth_stencil_format = DepthFormat;
            Info.target_info.view_mask = ViewMask;
            Info.target_info.enable_foveation = EnableFoveation;
            Pipeline = SDL_CreateGPUGraphicsPipeline(GpuDevice_, &Info);
        }
        if (Vertex)
            SDL_ReleaseGPUShader(GpuDevice_, Vertex);
        if (Fragment)
            SDL_ReleaseGPUShader(GpuDevice_, Fragment);
        return Pipeline;
    }

    [[nodiscard]] SDL_GPUTexture* GraphicsDeviceSystem::CreateDepthStencilTexture(Uint32 Width, Uint32 Height,
                                                                                  SDL_GPUTextureFormat Format,
                                                                                  Uint32 Layers,
                                                                                  SDL_GPUSampleCount Samples,
                                                                                  bool Transient, bool Subsampled)
    {
        if (!GpuDevice_ || Format == SDL_GPU_TEXTUREFORMAT_INVALID || Width == 0 || Height == 0 || Layers == 0)
            return nullptr;
        SDL_GPUTextureCreateInfo Info{};
        Info.type = Layers > 1 ? SDL_GPU_TEXTURETYPE_2D_ARRAY : SDL_GPU_TEXTURETYPE_2D;
        Info.format = Format;
        Info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
        if (Transient && Capabilities_.TransientTextures)
            Info.usage |= SDL_GPU_TEXTUREUSAGE_TRANSIENT;
        if (Subsampled)
            Info.usage |= SDL_GPU_TEXTUREUSAGE_SUBSAMPLED;
        Info.width = Width;
        Info.height = Height;
        Info.layer_count_or_depth = Layers;
        Info.num_levels = 1;
        Info.sample_count = Samples;
        return SDL_CreateGPUTexture(GpuDevice_, &Info);
    }

    [[nodiscard]] SDL_GPUTexture* GraphicsDeviceSystem::CreateGpuTextureFromSurface(SDL_Surface* Surface,
                                                                                    bool GenerateMipmaps)
    {
        if (!GpuDevice_ || !Surface)
        {
            return nullptr;
        }

        const RgbaSurface Rgba(Surface);
        if (!Rgba.Value)
            return nullptr;
        const std::uint64_t ByteCount =
            static_cast<std::uint64_t>(Rgba.Value->w) * static_cast<std::uint64_t>(Rgba.Value->h) * 4;
        if (Rgba.Value->w <= 0 || Rgba.Value->h <= 0 || Rgba.Value->w > std::numeric_limits<int>::max() / 4 ||
            ByteCount > std::numeric_limits<Uint32>::max())
        {
            SDL_SetError("Image dimensions exceed the GPU transfer limit");
            return nullptr;
        }
        SDL_GPUTextureCreateInfo TextureInfo{};
        TextureInfo.type = SDL_GPU_TEXTURETYPE_2D;
        TextureInfo.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB;
        const Uint32 Levels = GenerateMipmaps ? SurfaceMipLevels(Rgba.Value->w, Rgba.Value->h) : 1u;
        TextureInfo.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | (Levels > 1 ? SDL_GPU_TEXTUREUSAGE_COLOR_TARGET : 0);
        TextureInfo.width = static_cast<Uint32>(Rgba.Value->w);
        TextureInfo.height = static_cast<Uint32>(Rgba.Value->h);
        TextureInfo.layer_count_or_depth = 1;
        TextureInfo.num_levels = Levels;
        TextureInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
        TextureInfo.props = 0;
        SDL_GPUTexture* GpuTexture = SDL_CreateGPUTexture(GpuDevice_, &TextureInfo);
        if (!GpuTexture)
            return nullptr;
        const SDL_Rect Whole{0, 0, Rgba.Value->w, Rgba.Value->h};
        if (!UploadRgbaAreas(GpuTexture, Rgba.Value, std::span<const SDL_Rect>(&Whole, 1), GenerateMipmaps))
        {
            SDL_ReleaseGPUTexture(GpuDevice_, GpuTexture);
            return nullptr;
        }
        return GpuTexture;
    }

    [[nodiscard]] bool GraphicsDeviceSystem::UpdateGpuTextureFromSurface(SDL_GPUTexture* Texture, SDL_Surface* Surface,
                                                                         std::span<const SDL_Rect> Areas,
                                                                         bool GenerateMipmaps,
                                                                         SDL_GPUCommandBuffer* ExternalCmd)
    {
        if (!GpuDevice_ || !Texture || !Surface)
            return false;
        const RgbaSurface Rgba(Surface);
        return Rgba.Value && UploadRgbaAreas(Texture, Rgba.Value, Areas, GenerateMipmaps, ExternalCmd);
    }

    [[nodiscard]] SDL_GPUTexture* GraphicsDeviceSystem::CreateGpuCubeTextureFromSurfaces(
        const std::array<SDL_Surface*, 6>& Surfaces, Uint32* MipLevels)
    {
        if (!GpuDevice_ || !Surfaces[0] || Surfaces[0]->w <= 0)
            return nullptr;

        const int Side = Surfaces[0]->w;
        const std::uint64_t TotalBytes = static_cast<std::uint64_t>(Side) * Side * 4 * 6;
        if (Side > std::numeric_limits<int>::max() / 4 || TotalBytes > std::numeric_limits<Uint32>::max())
        {
            SDL_SetError("Cube image dimensions exceed the GPU transfer limit");
            return nullptr;
        }
        std::array<SDL_Surface*, 6> Faces{};
        const auto ReleaseFaces = [&]()
        {
            for (SDL_Surface* Face : Faces)
            {
                if (Face)
                    SDL_DestroySurface(Face);
            }
        };
        for (std::size_t Index = 0; Index < Faces.size(); ++Index)
        {
            if (!Surfaces[Index])
            {
                ReleaseFaces();
                return nullptr;
            }
            SDL_Surface* Converted = SDL_ConvertSurface(Surfaces[Index], SDL_PIXELFORMAT_RGBA32);
            if (!Converted)
            {
                ReleaseFaces();
                return nullptr;
            }
            if (Converted->w != Side || Converted->h != Side)
            {
                Faces[Index] = SDL_ScaleSurface(Converted, Side, Side, SDL_SCALEMODE_LINEAR);
                SDL_DestroySurface(Converted);
            }
            else
            {
                Faces[Index] = Converted;
            }
            if (!Faces[Index])
            {
                ReleaseFaces();
                return nullptr;
            }
        }

        SDL_GPUTextureCreateInfo TextureInfo{};
        TextureInfo.type = SDL_GPU_TEXTURETYPE_CUBE;
        TextureInfo.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB;
        TextureInfo.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        TextureInfo.width = static_cast<Uint32>(Side);
        TextureInfo.height = static_cast<Uint32>(Side);
        TextureInfo.layer_count_or_depth = 6;
        TextureInfo.num_levels = 1;
        // Generating mipmaps renders into the texture, which the device may not allow for this format.
        if (MipLevels && SDL_GPUTextureSupportsFormat(GpuDevice_, TextureInfo.format, TextureInfo.type,
                                                      SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET))
        {
            TextureInfo.usage |= SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
            while ((Side >> TextureInfo.num_levels) > 0)
                ++TextureInfo.num_levels;
        }
        TextureInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
        SDL_GPUTexture* CubeTexture = SDL_CreateGPUTexture(GpuDevice_, &TextureInfo);
        if (!CubeTexture)
        {
            ReleaseFaces();
            return nullptr;
        }

        const Uint32 FaceBytes = static_cast<Uint32>(TotalBytes / 6);
        SDL_GPUTransferBufferCreateInfo TransferInfo{};
        TransferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        TransferInfo.size = FaceBytes * 6;
        SDL_GPUTransferBuffer* Transfer = SDL_CreateGPUTransferBuffer(GpuDevice_, &TransferInfo);
        if (!Transfer)
        {
            SDL_ReleaseGPUTexture(GpuDevice_, CubeTexture);
            ReleaseFaces();
            return nullptr;
        }

        Uint8* Destination = static_cast<Uint8*>(SDL_MapGPUTransferBuffer(GpuDevice_, Transfer, false));
        if (!Destination)
        {
            SDL_ReleaseGPUTransferBuffer(GpuDevice_, Transfer);
            SDL_ReleaseGPUTexture(GpuDevice_, CubeTexture);
            ReleaseFaces();
            return nullptr;
        }
        const int RowBytes = Side * 4;
        for (std::size_t FaceIndex = 0; FaceIndex < Faces.size(); ++FaceIndex)
        {
            const Uint8* Source = static_cast<const Uint8*>(Faces[FaceIndex]->pixels);
            Uint8* FaceDestination = Destination + FaceIndex * FaceBytes;
            for (int Y = 0; Y < Side; ++Y)
                SDL_memcpy(FaceDestination + Y * RowBytes, Source + Y * Faces[FaceIndex]->pitch, RowBytes);
        }
        SDL_UnmapGPUTransferBuffer(GpuDevice_, Transfer);
        ReleaseFaces();

        SDL_GPUCommandBuffer* CommandBuffer = SDL_AcquireGPUCommandBuffer(GpuDevice_);
        if (!CommandBuffer)
        {
            SDL_ReleaseGPUTransferBuffer(GpuDevice_, Transfer);
            SDL_ReleaseGPUTexture(GpuDevice_, CubeTexture);
            return nullptr;
        }
        GpuCommandBuffer Pending(CommandBuffer);
        SDL_GPUCopyPass* CopyPass = SDL_BeginGPUCopyPass(CommandBuffer);
        if (!CopyPass)
        {
            Pending.Abandon();
            SDL_ReleaseGPUTransferBuffer(GpuDevice_, Transfer);
            SDL_ReleaseGPUTexture(GpuDevice_, CubeTexture);
            return nullptr;
        }
        for (Uint32 FaceIndex = 0; FaceIndex < 6; ++FaceIndex)
        {
            SDL_GPUTextureTransferInfo SourceInfo{};
            SourceInfo.transfer_buffer = Transfer;
            SourceInfo.offset = FaceIndex * FaceBytes;
            SourceInfo.pixels_per_row = static_cast<Uint32>(Side);
            SourceInfo.rows_per_layer = static_cast<Uint32>(Side);
            SDL_GPUTextureRegion DestinationRegion{};
            DestinationRegion.texture = CubeTexture;
            DestinationRegion.layer = FaceIndex;
            DestinationRegion.w = static_cast<Uint32>(Side);
            DestinationRegion.h = static_cast<Uint32>(Side);
            DestinationRegion.d = 1;
            SDL_UploadToGPUTexture(CopyPass, &SourceInfo, &DestinationRegion, false);
        }
        SDL_EndGPUCopyPass(CopyPass);
        if (TextureInfo.num_levels > 1)
            SDL_GenerateMipmapsForGPUTexture(CommandBuffer, CubeTexture);
        if (!Pending.Submit())
        {
            SDL_ReleaseGPUTransferBuffer(GpuDevice_, Transfer);
            SDL_ReleaseGPUTexture(GpuDevice_, CubeTexture);
            return nullptr;
        }
        SDL_ReleaseGPUTransferBuffer(GpuDevice_, Transfer);
        if (MipLevels)
            *MipLevels = TextureInfo.num_levels;
        return CubeTexture;
    }

    [[nodiscard]] bool GraphicsDeviceSystem::CreateGpuWhiteTexture()
    {
        if (!GpuDevice_)
        {
            return false;
        }
        SDL_Surface* Surface = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_RGBA32);
        if (!Surface)
        {
            return false;
        }
        const Uint32 White = SDL_MapSurfaceRGBA(Surface, 255, 255, 255, 255);
        SDL_FillSurfaceRect(Surface, nullptr, White);
        WhiteGpuTexture_ = CreateGpuTextureFromSurface(Surface, false);
        const std::array<SDL_Surface*, 6> CubeFaces{Surface, Surface, Surface, Surface, Surface, Surface};
        WhiteCubeGpuTexture_ = CreateGpuCubeTextureFromSurfaces(CubeFaces);
        SDL_DestroySurface(Surface);
        return WhiteGpuTexture_ != nullptr && WhiteCubeGpuTexture_ != nullptr;
    }

    bool GraphicsDeviceSystem::LoadEffect(const std::string& Path, int EffectId, int TextureFlag,
                                          int DoNotGenerateExtraData, std::string* Error)
    {
        std::string IgnoredError;
        std::string& Diagnostic = Error ? *Error : IgnoredError;
        EffectErrors_.clear();
        if (!LoadEffectResource(Path, EffectId, TextureFlag, DoNotGenerateExtraData, false, &Diagnostic))
        {
            EffectErrors_.push_back(Diagnostic);
            return false;
        }
        return true;
    }

    bool GraphicsDeviceSystem::DeleteEffect(int EffectId, std::string* Error)
    {
        if (EffectId <= 0)
        {
            if (Error)
                *Error = "DELETE EFFECT requires a positive effect number";
            return false;
        }
        const auto It = Effects_.find(EffectId);
        if (It == Effects_.end())
            return true;
        ReleaseEffectPipelines(It->second);
        Effects_.erase(It);
        Kernel_.Objects().ClearEffectReferences(EffectId);
        return true;
    }

    int GraphicsDeviceSystem::EffectExist(int EffectId) const
    {
        return EffectId > 0 && Effects_.contains(EffectId) ? 1 : 0;
    }

    bool GraphicsDeviceSystem::SetEffectOn(int ObjectId, const std::string& Path, int TextureFlag, std::string* Error)
    {
        std::string IgnoredError;
        std::string& Diagnostic = Error ? *Error : IgnoredError;
        if (ObjectId <= 0 || !Kernel_.Objects().GetObject(ObjectId))
        {
            Diagnostic = "SET EFFECT ON requires existing object " + std::to_string(ObjectId);
            return false;
        }
        const int EffectId = -ObjectId;
        EffectErrors_.clear();
        if (!LoadEffectResource(Path, EffectId, TextureFlag, 0, true, &Diagnostic))
        {
            EffectErrors_.push_back(Diagnostic);
            return false;
        }
        if (!Kernel_.Objects().SetObjectEffect(ObjectId, EffectId, Error))
            return false;
        return true;
    }

    void GraphicsDeviceSystem::DeleteObjectEffect(int ObjectId)
    {
        if (ObjectId <= 0)
            return;
        const auto It = Effects_.find(-ObjectId);
        if (It == Effects_.end())
            return;
        ReleaseEffectPipelines(It->second);
        Effects_.erase(It);
    }

    bool GraphicsDeviceSystem::HasEffect(int EffectId) const
    {
        return EffectId != 0 && Effects_.contains(EffectId);
    }

    bool GraphicsDeviceSystem::EffectUsesObjectTexture(int EffectId) const
    {
        const auto It = Effects_.find(EffectId);
        return It != Effects_.end() && It->second.TextureFlag == 0;
    }

    bool GraphicsDeviceSystem::EffectDoesNotGenerateExtraData(int EffectId) const
    {
        const auto It = Effects_.find(EffectId);
        return It != Effects_.end() && It->second.DoNotGenerateExtraData != 0;
    }

    Uint32 GraphicsDeviceSystem::EffectFragmentSamplerCount(int EffectId) const
    {
        const auto It = Effects_.find(EffectId);
        if (It == Effects_.end())
            return 0;
        const auto Technique = It->second.Techniques.find(It->second.CurrentTechnique);
        return Technique != It->second.Techniques.end() ? Technique->second.Fragment.SamplerCount : 0;
    }

    bool GraphicsDeviceSystem::SetEffectConstantBoolean(int EffectId, const std::string& Name, bool Value,
                                                        std::string* Error)
    {
        const std::uint32_t Packed = Value ? 1U : 0U;
        if (!SetEffectConstant(EffectId, Name, EffectParameterKind::Boolean, &Packed, sizeof(Packed), Error))
            return false;
        return true;
    }

    bool GraphicsDeviceSystem::SetEffectConstantInteger(int EffectId, const std::string& Name, int Value,
                                                        std::string* Error)
    {
        const std::int32_t Packed = static_cast<std::int32_t>(Value);
        if (!SetEffectConstant(EffectId, Name, EffectParameterKind::Integer, &Packed, sizeof(Packed), Error))
            return false;
        return true;
    }

    bool GraphicsDeviceSystem::SetEffectConstantFloat(int EffectId, const std::string& Name, float Value,
                                                      std::string* Error)
    {
        if (!SetEffectConstant(EffectId, Name, EffectParameterKind::Float, &Value, sizeof(Value), Error))
            return false;
        return true;
    }

    bool GraphicsDeviceSystem::SetEffectConstantVector(int EffectId, const std::string& Name,
                                                       const std::array<float, 4>& Value, std::string* Error)
    {
        if (!SetEffectConstant(EffectId, Name, EffectParameterKind::Vector, Value.data(), sizeof(Value), Error))
            return false;
        return true;
    }

    bool GraphicsDeviceSystem::SetEffectConstantMatrix(int EffectId, const std::string& Name,
                                                       const std::array<float, 16>& Value, std::string* Error)
    {
        const auto It = Effects_.find(EffectId);
        if (It == Effects_.end())
        {
            if (Error)
                *Error = "effect " + std::to_string(EffectId) + " does not exist";
            return false;
        }
        if (!It->second.Transpose)
        {
            if (!SetEffectConstant(EffectId, Name, EffectParameterKind::Matrix, Value.data(), sizeof(Value), Error))
                return false;
            return true;
        }

        std::array<float, 16> Transposed{};
        for (std::size_t Row = 0; Row < 4; ++Row)
            for (std::size_t Column = 0; Column < 4; ++Column)
                Transposed[Row * 4 + Column] = Value[Column * 4 + Row];
        if (!SetEffectConstant(EffectId, Name, EffectParameterKind::Matrix, Transposed.data(), sizeof(Transposed),
                               Error))
            return false;
        return true;
    }

    bool GraphicsDeviceSystem::SetEffectTechnique(int EffectId, const std::string& Name, std::string* Error)
    {
        if (EffectId <= 0)
        {
            if (Error)
                *Error = "SET EFFECT TECHNIQUE requires a positive effect number";
            return false;
        }
        const auto It = Effects_.find(EffectId);
        if (It == Effects_.end())
        {
            if (Error)
                *Error = "effect " + std::to_string(EffectId) + " does not exist";
            return false;
        }
        if (!It->second.Techniques.contains(Name))
        {
            if (Error)
                *Error = "effect " + std::to_string(EffectId) + " has no technique " + Name;
            return false;
        }
        It->second.CurrentTechnique = Name;
        return true;
    }

    bool GraphicsDeviceSystem::SetEffectTranspose(int EffectId, int Flag, std::string* Error)
    {
        if (EffectId <= 0)
        {
            if (Error)
                *Error = "SET EFFECT TRANSPOSE requires a positive effect number";
            return false;
        }
        const auto It = Effects_.find(EffectId);
        if (It == Effects_.end())
        {
            if (Error)
                *Error = "effect " + std::to_string(EffectId) + " does not exist";
            return false;
        }
        It->second.Transpose = Flag != 0;
        return true;
    }

    std::string GraphicsDeviceSystem::EffectTechniqueName(int EffectId) const
    {
        const auto It = Effects_.find(EffectId);
        return It != Effects_.end() ? It->second.CurrentTechnique : std::string{};
    }

    bool GraphicsDeviceSystem::EffectTransposeEnabled(int EffectId) const
    {
        const auto It = Effects_.find(EffectId);
        return It != Effects_.end() && It->second.Transpose;
    }

    bool GraphicsDeviceSystem::EffectParameters(std::vector<EffectParameterInfo>& Output, int EffectId,
                                                std::string* Error) const
    {
        if (EffectId <= 0)
        {
            if (Error)
                *Error = "effect checklist requires a positive effect number";
            return false;
        }
        const auto It = Effects_.find(EffectId);
        if (It == Effects_.end())
        {
            if (Error)
                *Error = "effect " + std::to_string(EffectId) + " does not exist";
            return false;
        }
        const auto TechniqueIt = It->second.Techniques.find(It->second.CurrentTechnique);
        if (TechniqueIt == It->second.Techniques.end())
        {
            Output.clear();
            return true;
        }

        std::vector<EffectParameterInfo> Result;
        const auto Append = [&](const EffectStage& Stage)
        {
            for (const EffectParameter& Parameter : Stage.Parameters)
            {
                if (std::any_of(Result.begin(), Result.end(),
                                [&](const EffectParameterInfo& Existing) { return Existing.Name == Parameter.Name; }))
                    continue;
                int LegacyClass = 0;
                int LegacyType = 0;
                switch (Parameter.Kind)
                {
                    case EffectParameterKind::Boolean:
                        LegacyType = 1;
                        break;
                    case EffectParameterKind::Integer:
                        LegacyType = 2;
                        break;
                    case EffectParameterKind::Float:
                        LegacyType = 3;
                        break;
                    case EffectParameterKind::Vector:
                        LegacyClass = 1;
                        LegacyType = 3;
                        break;
                    case EffectParameterKind::Matrix:
                        LegacyClass = Parameter.RowMajor ? 2 : 3;
                        LegacyType = 3;
                        break;
                    case EffectParameterKind::Opaque:
                        break;
                }
                Result.push_back({Parameter.Name, Parameter.Kind, Parameter.Automatic, LegacyClass, LegacyType});
            }
        };
        Append(TechniqueIt->second.Vertex);
        Append(TechniqueIt->second.Fragment);
        Output = std::move(Result);
        return true;
    }

    const std::vector<std::string>& GraphicsDeviceSystem::EffectErrors() const
    {
        return EffectErrors_;
    }

    bool GraphicsDeviceSystem::SetEffectConstant(int EffectId, const std::string& Name, EffectParameterKind Kind,
                                                 const void* Data, std::size_t Size, std::string* Error)
    {
        if (EffectId <= 0)
        {
            if (Error)
                *Error = "SET EFFECT CONSTANT requires a positive effect number";
            return false;
        }
        const auto It = Effects_.find(EffectId);
        if (It == Effects_.end())
        {
            if (Error)
                *Error = "effect " + std::to_string(EffectId) + " does not exist";
            return false;
        }
        if (Name.empty())
        {
            if (Error)
                *Error = "effect constant name cannot be empty";
            return false;
        }

        std::vector<std::pair<EffectStage*, EffectParameter*>> Targets;
        for (auto& [TechniqueName, Technique] : It->second.Techniques)
        {
            (void)TechniqueName;
            const auto Collect = [&](EffectStage& Stage)
            {
                for (EffectParameter& Parameter : Stage.Parameters)
                {
                    if (Parameter.Name != Name)
                        continue;
                    const bool CompatibleKind =
                        Parameter.Kind == Kind ||
                        (Kind == EffectParameterKind::Boolean && Parameter.Kind == EffectParameterKind::Integer);
                    if (!CompatibleKind || Parameter.Size < Size || Stage.UniformData.size() < Size ||
                        Parameter.Offset > Stage.UniformData.size() - Size)
                    {
                        if (Error)
                            *Error = "effect constant " + Name + " has an incompatible type";
                        return false;
                    }
                    Targets.emplace_back(&Stage, &Parameter);
                }
                return true;
            };
            if (!Collect(Technique.Vertex))
                return false;
            if (!Collect(Technique.Fragment))
                return false;
        }
        if (Targets.empty())
        {
            if (Error)
                *Error = "effect constant " + Name + " does not exist";
            return false;
        }
        for (const auto& [Stage, Parameter] : Targets)
        {
            std::memcpy(Stage->UniformData.data() + Parameter->Offset, Data, Size);
            Parameter->Manual = true;
        }
        return true;
    }

    void GraphicsDeviceSystem::PushEffectUniformData(SDL_GPUCommandBuffer* CommandBuffer, int EffectId,
                                                     const GpuVertexUniforms& VertexUniforms,
                                                     const GpuFragmentUniforms& FragmentUniforms) const
    {
        if (!CommandBuffer)
            return;
        const auto It = Effects_.find(EffectId);
        if (It == Effects_.end())
            return;
        const auto TechniqueIt = It->second.Techniques.find(It->second.CurrentTechnique);
        if (TechniqueIt == It->second.Techniques.end())
            return;

        const EffectTechnique& Technique = TechniqueIt->second;
        if (Technique.Vertex.UniformBufferCount != 0)
        {
            if (Technique.Vertex.UniformData.empty())
            {
                SDL_PushGPUVertexUniformData(CommandBuffer, 0, &VertexUniforms, sizeof(VertexUniforms));
            }
            else
            {
                EffectUniformScratch_.assign(Technique.Vertex.UniformData.begin(), Technique.Vertex.UniformData.end());
                for (const EffectParameter& Parameter : Technique.Vertex.Parameters)
                {
                    if (Parameter.Automatic && !Parameter.Manual && Parameter.Size >= sizeof(VertexUniforms) &&
                        Parameter.Offset <= EffectUniformScratch_.size() - sizeof(VertexUniforms))
                        std::memcpy(EffectUniformScratch_.data() + Parameter.Offset, &VertexUniforms,
                                    sizeof(VertexUniforms));
                }
                SDL_PushGPUVertexUniformData(CommandBuffer, 0, EffectUniformScratch_.data(),
                                             static_cast<Uint32>(EffectUniformScratch_.size()));
            }
        }
        if (Technique.Fragment.UniformBufferCount != 0)
        {
            if (Technique.Fragment.UniformData.empty())
                SDL_PushGPUFragmentUniformData(CommandBuffer, 0, &FragmentUniforms, sizeof(FragmentUniforms));
            else
                SDL_PushGPUFragmentUniformData(CommandBuffer, 0, Technique.Fragment.UniformData.data(),
                                               static_cast<Uint32>(Technique.Fragment.UniformData.size()));
        }
    }

    bool GraphicsDeviceSystem::LoadEffectResource(const std::string& Path, int EffectId, int TextureFlag,
                                                  int DoNotGenerateExtraData, bool Internal, std::string* Error)
    {
        namespace fs = std::filesystem;
        if ((!Internal && EffectId <= 0) || (Internal && EffectId >= 0))
        {
            if (Error)
                *Error = "LOAD EFFECT requires a positive effect number";
            return false;
        }
        if (TextureFlag != 0 && TextureFlag != 1)
        {
            if (Error)
                *Error = "LOAD EFFECT texture flag must be zero or one";
            return false;
        }
        if (DoNotGenerateExtraData != 0 && DoNotGenerateExtraData != 1)
        {
            if (Error)
                *Error = "LOAD EFFECT extra-data flag must be zero or one";
            return false;
        }

        fs::path Requested = dbc::PathFromUtf8(Path);
        std::string Filename = dbc::PathToUtf8(Requested.filename());
        std::transform(Filename.begin(), Filename.end(), Filename.begin(),
                       [](unsigned char Character) { return static_cast<char>(std::tolower(Character)); });
        fs::path ManifestPath;
        if (Filename.ends_with(".effect.json"))
        {
            ManifestPath = Requested;
        }
        else if (Requested.has_extension())
        {
            ManifestPath = (std::filesystem::path(Requested).replace_extension(".effect.json"));
        }
        else
        {
            if (Error)
                *Error = "LOAD EFFECT requires an .fx, .hlsl or .effect.json file";
            return false;
        }

        std::ifstream Stream(ManifestPath, std::ios::binary);
        if (!Stream)
        {
            if (ContainsLegacyShaderAssembly(Requested))
            {
                if (Error)
                    *Error =
                        "LOAD EFFECT does not support legacy DirectX shader assembly in " + dbc::PathToUtf8(Requested);
                return false;
            }
            {
                if (Error)
                    *Error = "LOAD EFFECT cannot read compiled manifest " + dbc::PathToUtf8(ManifestPath);
                return false;
            }
        }

        EffectResource Loaded;
        Loaded.ManifestPath = dbc::PathToUtf8(ManifestPath);
        Loaded.TextureFlag = TextureFlag;
        Loaded.DoNotGenerateExtraData = DoNotGenerateExtraData;
        const auto ManifestFailure = [&](std::string Message)
        {
            if (Error)
                *Error = "LOAD EFFECT invalid manifest " + dbc::PathToUtf8(ManifestPath) + ": " + Message;
            return false;
        };
        const auto ReadInteger = [&](const nlohmann::json& Node, const char* Name, int& Value)
        {
            const auto& Field = Node.at(Name);
            if (!Field.is_number_integer() ||
                (Field.is_number_unsigned()
                     ? Field.get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<int>::max())
                     : Field.get<std::int64_t>() < std::numeric_limits<int>::min() ||
                           Field.get<std::int64_t>() > std::numeric_limits<int>::max()))
                return ManifestFailure(std::string("invalid integer field ") + Name);
            Value = Field.get<int>();
            return true;
        };
        try
        {
            const nlohmann::json Manifest = nlohmann::json::parse(Stream);
            if (Manifest.at("format") != "opendbc-effect-v1")
                return ManifestFailure("unsupported effect manifest format");

            const auto ReadStage =
                [&](const nlohmann::json& Node, const std::string& Name, EffectStage& Stage, bool Vertex)
            {
                const auto ReadSibling = [&](const char* Field, fs::path& File)
                {
                    File = dbc::PathFromUtf8(Node.at(Field).get<std::string>());
                    if (File.empty() || File.is_absolute() || File.has_parent_path() || File == "." || File == ".." ||
                        dbc::PathToUtf8(File).find_first_of("\\:") != std::string::npos)
                        return ManifestFailure(Name + " stage file must be a sibling filename");
                    return true;
                };
                const auto ReadEntryPoint = [&](const char* Field, std::string& EntryPoint)
                {
                    EntryPoint = Node.at(Field).get<std::string>();
                    if (EntryPoint.empty() || EntryPoint.find_first_of(" \t\r\n") != std::string::npos)
                        return ManifestFailure(Name + " stage entry point is invalid");
                    return true;
                };
                fs::path File;
                fs::path MslFile;
                if (!ReadSibling("file", File) || !ReadSibling("msl_file", MslFile) ||
                    !ReadEntryPoint("entry_point", Stage.EntryPoint) ||
                    !ReadEntryPoint("msl_entry_point", Stage.MslEntryPoint))
                    return false;

                const nlohmann::json& Resources = Node.at("resources");
                int Samplers{};
                if (!ReadInteger(Resources, "samplers", Samplers))
                    return false;
                int UniformBuffers{};
                if (!ReadInteger(Resources, "uniform_buffers", UniformBuffers))
                    return false;
                int StorageTextures{};
                if (!ReadInteger(Resources, "storage_textures", StorageTextures))
                    return false;
                int StorageBuffers{};
                if (!ReadInteger(Resources, "storage_buffers", StorageBuffers))
                    return false;
                if (Samplers < 0 || UniformBuffers < 0 || StorageTextures != 0 || StorageBuffers != 0)
                    return ManifestFailure(Name + " stage uses unsupported GPU resources");
                if ((Vertex && Samplers != 0) || (!Vertex && Samplers > 1) || UniformBuffers > 1)
                    return ManifestFailure(Name + " stage exceeds the portable effect ABI");
                Stage.SamplerCount = static_cast<Uint32>(Samplers);
                Stage.UniformBufferCount = static_cast<Uint32>(UniformBuffers);

                if (Node.contains("uniform_blocks"))
                {
                    const nlohmann::json& Blocks = Node.at("uniform_blocks");
                    if (!Blocks.is_array() || static_cast<int>(Blocks.size()) != UniformBuffers)
                        return ManifestFailure(Name + " uniform reflection does not match its resources");
                    if (UniformBuffers == 1)
                    {
                        const nlohmann::json& Block = Blocks.front();
                        int DescriptorSet{};
                        if (!ReadInteger(Block, "set", DescriptorSet))
                            return false;
                        int Binding{};
                        if (!ReadInteger(Block, "binding", Binding))
                            return false;
                        int BufferSize{};
                        if (!ReadInteger(Block, "size", BufferSize))
                            return false;
                        if (DescriptorSet != (Vertex ? 1 : 3) || Binding != 0 || BufferSize <= 0 || BufferSize > 16384)
                            return ManifestFailure(Name + " uniform buffer does not match the portable effect ABI");
                        Stage.UniformData.assign(static_cast<std::size_t>(BufferSize), 0);

                        std::set<std::string> ParameterNames;
                        if (!Block.at("parameters").is_array())
                            return ManifestFailure("effect parameters must be an array");
                        for (const nlohmann::json& ParameterNode : Block.at("parameters"))
                        {
                            EffectParameter Parameter;
                            Parameter.Name = ParameterNode.at("name").get<std::string>();
                            const std::string Kind = ParameterNode.at("kind").get<std::string>();
                            if (Kind == "boolean")
                                Parameter.Kind = EffectParameterKind::Boolean;
                            else if (Kind == "integer")
                                Parameter.Kind = EffectParameterKind::Integer;
                            else if (Kind == "float")
                                Parameter.Kind = EffectParameterKind::Float;
                            else if (Kind == "vector")
                                Parameter.Kind = EffectParameterKind::Vector;
                            else if (Kind == "matrix")
                                Parameter.Kind = EffectParameterKind::Matrix;
                            else if (Kind != "opaque")
                                return ManifestFailure(Name + " uniform parameter kind is invalid");
                            int Offset{};
                            if (!ReadInteger(ParameterNode, "offset", Offset))
                                return false;
                            int Size{};
                            if (!ReadInteger(ParameterNode, "size", Size))
                                return false;
                            if (Parameter.Name.empty() || !ParameterNames.insert(Parameter.Name).second || Offset < 0 ||
                                Size <= 0 || Offset > BufferSize - Size)
                                return ManifestFailure(Name + " uniform parameter layout is invalid");
                            Parameter.Offset = static_cast<Uint32>(Offset);
                            Parameter.Size = static_cast<Uint32>(Size);
                            Parameter.RowMajor = ParameterNode.value("row_major", false);
                            Parameter.Automatic =
                                Vertex && (Parameter.Name == "ViewProj" || Parameter.Name == "ViewProjection") &&
                                Parameter.Kind == EffectParameterKind::Matrix;
                            Stage.Parameters.push_back(std::move(Parameter));
                        }
                    }
                }

                if (Vertex && Node.contains("inputs"))
                {
                    constexpr int Components[] = {3, 3, 4, 2, 4, 4, 4};
                    std::set<int> Locations;
                    if (!Node.at("inputs").is_array())
                        return ManifestFailure("vertex inputs must be an array");
                    for (const nlohmann::json& Input : Node.at("inputs"))
                    {
                        int Location{};
                        if (!ReadInteger(Input, "location", Location))
                            return false;
                        int ComponentCount{};
                        if (!ReadInteger(Input, "components", ComponentCount))
                            return false;
                        const std::string Type = Input.at("type").get<std::string>();
                        if (Location < 0 || Location >= static_cast<int>(std::size(Components)) ||
                            ComponentCount != Components[Location] || Type != "float32" ||
                            !Locations.insert(Location).second)
                            return ManifestFailure("vertex inputs do not match the OpenDBC effect ABI");
                    }
                }

                std::error_code PathError;
                const fs::path StageRoot = fs::weakly_canonical(
                    ManifestPath.has_parent_path() ? ManifestPath.parent_path() : dbc::PathFromUtf8("."), PathError);
                if (PathError)
                    return ManifestFailure("cannot resolve the stage directory: " + PathError.message());
                const fs::path StagePath = fs::weakly_canonical(StageRoot / File, PathError);
                if (PathError || StagePath.parent_path() != StageRoot)
                    return ManifestFailure(Name + " stage file must remain inside its manifest directory");
                const fs::path MslPath = fs::weakly_canonical(StageRoot / MslFile, PathError);
                if (PathError || MslPath.parent_path() != StageRoot)
                    return ManifestFailure(Name + " stage file must remain inside its manifest directory");
                Stage.Msl = LoadFileBytes(dbc::PathToUtf8(MslPath));
                if (Stage.Msl.empty() || std::find(Stage.Msl.begin(), Stage.Msl.end(), Uint8{0}) != Stage.Msl.end())
                    return ManifestFailure(Name + " stage is not valid MSL source");
                Stage.Bytecode = LoadFileBytes(dbc::PathToUtf8(StagePath));
                std::uint32_t Magic = 0;
                if (Stage.Bytecode.size() < sizeof(Magic) || Stage.Bytecode.size() % sizeof(Magic) != 0)
                    return ManifestFailure(Name + " stage is not valid SPIR-V");
                std::memcpy(&Magic, Stage.Bytecode.data(), sizeof(Magic));
                if (Magic != UINT32_C(0x07230203))
                    return ManifestFailure(Name + " stage has an invalid SPIR-V header");
                return true;
            };

            const auto ReadTechnique =
                [&](const nlohmann::json& Stages, const std::string& Name, EffectTechnique& Technique)
            {
                if (!ReadStage(Stages.at("vertex"), Name + " vertex", Technique.Vertex, true))
                    return false;
                if (!ReadStage(Stages.at("fragment"), Name + " fragment", Technique.Fragment, false))
                    return false;
                return true;
            };

            EffectTechnique Default;
            if (!ReadTechnique(Manifest.at("stages"), "default", Default))
                return false;
            Loaded.Techniques.emplace("default", std::move(Default));
            if (Manifest.contains("techniques"))
            {
                const nlohmann::json& Techniques = Manifest.at("techniques");
                if (!Techniques.is_array() || Techniques.size() > 16)
                    return ManifestFailure("effect techniques are invalid");
                for (const nlohmann::json& TechniqueNode : Techniques)
                {
                    const std::string Name = TechniqueNode.at("name").get<std::string>();
                    if (Name.empty() || Name == "default" || Name.find_first_of(" \t\r\n") != std::string::npos ||
                        Loaded.Techniques.contains(Name))
                        return ManifestFailure("effect technique name is invalid");
                    EffectTechnique Technique;
                    if (!ReadTechnique(TechniqueNode.at("stages"), Name, Technique))
                        return false;
                    Loaded.Techniques.emplace(Name, std::move(Technique));
                }
            }

            std::unordered_map<std::string, std::pair<EffectParameterKind, bool>> ParameterTypes;
            for (const auto& [TechniqueName, Technique] : Loaded.Techniques)
            {
                (void)TechniqueName;
                const auto ValidateParameters = [&](const EffectStage& Stage)
                {
                    for (const EffectParameter& Parameter : Stage.Parameters)
                    {
                        const auto [It, Inserted] =
                            ParameterTypes.emplace(Parameter.Name, std::pair{Parameter.Kind, Parameter.RowMajor});
                        if (!Inserted &&
                            (It->second.first != Parameter.Kind || (Parameter.Kind == EffectParameterKind::Matrix &&
                                                                    It->second.second != Parameter.RowMajor)))
                            return ManifestFailure("effect constant " + Parameter.Name +
                                                   " has inconsistent technique layouts");
                    }
                    return true;
                };
                if (!ValidateParameters(Technique.Vertex))
                    return false;
                if (!ValidateParameters(Technique.Fragment))
                    return false;
            }
        }
        catch (const nlohmann::json::exception& JsonError)
        {
            if (Error)
                *Error = "LOAD EFFECT invalid manifest " + dbc::PathToUtf8(ManifestPath) + ": " + JsonError.what();
            return false;
        }

        const auto Existing = Effects_.find(EffectId);
        if (Existing != Effects_.end())
        {
            ReleaseEffectPipelines(Existing->second);
            Effects_.erase(Existing);
        }
        Effects_.emplace(EffectId, std::move(Loaded));
        return true;
    }

    [[nodiscard]] SDL_GPUShader* GraphicsDeviceSystem::EngineShader(ShaderSlot Slot)
    {
        const std::size_t Index = static_cast<std::size_t>(Slot);
        if (EngineShaders_[Index])
            return EngineShaders_[Index];

        SDL_GPUShader* Shader = nullptr;
        switch (Slot)
        {
            case ShaderSlot::VsTri:
                Shader = CreateEngineShader("dbclassic_tri", SDL_GPU_SHADERSTAGE_VERTEX, 0, 2, "VSMain");
                break;
            case ShaderSlot::VsMesh:
                Shader = CreateEngineShader("dbclassic_mesh", SDL_GPU_SHADERSTAGE_VERTEX, 0, 2, "VSMesh");
                break;
            case ShaderSlot::VsMeshSimple:
                Shader = CreateEngineShader("dbclassic_mesh_simple", SDL_GPU_SHADERSTAGE_VERTEX, 0, 2, "VSMeshSimple");
                break;
            case ShaderSlot::VsShadow:
                Shader = CreateEngineShader("shadow_volume", SDL_GPU_SHADERSTAGE_VERTEX, 0, 2, "VSMain");
                break;
            case ShaderSlot::FsFull:
                Shader = CreateEngineShader("dbclassic_tri", SDL_GPU_SHADERSTAGE_FRAGMENT, 9, 3, "PSMain");
                break;
            case ShaderSlot::FsOpaque:
                Shader =
                    CreateEngineShader("dbclassic_tri_opaque", SDL_GPU_SHADERSTAGE_FRAGMENT, 9, 3, "PSMainOpaque");
                break;
            case ShaderSlot::FsSimple:
                Shader =
                    CreateEngineShader("dbclassic_tri_simple", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1, "PSMainSimple");
                break;
            case ShaderSlot::FsSimpleOpaque:
                Shader = CreateEngineShader("dbclassic_tri_simple_opaque", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1,
                                            "PSMainSimpleOpaque");
                break;
            case ShaderSlot::FsShadow:
                Shader = CreateEngineShader("shadow_volume", SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0, "PSMain");
                break;
            case ShaderSlot::VsTriMultiview:
                Shader = CreateEngineShader("dbclassic_tri_multiview", SDL_GPU_SHADERSTAGE_VERTEX, 0, 2, "VSMain");
                break;
            case ShaderSlot::VsMeshMultiview:
                Shader = CreateEngineShader("dbclassic_mesh_multiview", SDL_GPU_SHADERSTAGE_VERTEX, 0, 2, "VSMesh");
                break;
            case ShaderSlot::VsMeshSimpleMultiview:
                Shader = CreateEngineShader("dbclassic_mesh_simple_multiview", SDL_GPU_SHADERSTAGE_VERTEX, 0, 2,
                                            "VSMeshSimple");
                break;
            case ShaderSlot::VsShadowMultiview:
                Shader = CreateEngineShader("shadow_volume_multiview", SDL_GPU_SHADERSTAGE_VERTEX, 0, 2, "VSMain");
                break;
            case ShaderSlot::FsFullMultiview:
                Shader = CreateEngineShader("dbclassic_tri_multiview", SDL_GPU_SHADERSTAGE_FRAGMENT, 9, 3, "PSMain");
                break;
            case ShaderSlot::FsOpaqueMultiview:
                Shader = CreateEngineShader("dbclassic_tri_opaque_multiview", SDL_GPU_SHADERSTAGE_FRAGMENT, 9, 3,
                                            "PSMainOpaque");
                break;
            case ShaderSlot::FsSimpleMultiview:
                Shader = CreateEngineShader("dbclassic_tri_simple_multiview", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1,
                                            "PSMainSimple");
                break;
            case ShaderSlot::FsSimpleOpaqueMultiview:
                Shader = CreateEngineShader("dbclassic_tri_simple_opaque_multiview", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1,
                                            "PSMainSimpleOpaque");
                break;
            case ShaderSlot::FsShadowMultiview:
                Shader = CreateEngineShader("shadow_volume_multiview", SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0, "PSMain");
                break;
            case ShaderSlot::Count:
                break;
        }
        EngineShaders_[Index] = Shader;
        return Shader;
    }

    [[nodiscard]] SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::GetPipeline(const PipelineKey& RawKey)
    {
        if (!GpuDevice_)
            return nullptr;
        PipelineKey Key = RawKey;
        if (Key.ColorFormat == SDL_GPU_TEXTUREFORMAT_INVALID)
            Key.ColorFormat = GpuColorFormat_;
        if (Key.DepthFormat == SDL_GPU_TEXTUREFORMAT_INVALID)
            Key.DepthFormat = GpuDepthFormat_;
        if (Key.ColorFormat == SDL_GPU_TEXTUREFORMAT_INVALID || Key.DepthFormat == SDL_GPU_TEXTUREFORMAT_INVALID)
            return nullptr;
        if (Key.Stencil != PipelineStencilMode::None && !GpuStencilSupported_)
            return nullptr;

        if (const auto It = Pipelines_.find(Key); It != Pipelines_.end())
            return It->second;

        const bool Multiview = Key.ViewMask != 0;
        ShaderSlot VertexSlot = Multiview ? ShaderSlot::VsTriMultiview : ShaderSlot::VsTri;
        ShaderSlot FragmentSlot = Multiview ? ShaderSlot::FsFullMultiview : ShaderSlot::FsFull;
        bool IsMesh = false;
        bool IsTerrain = false;
        bool IsShadowVolume = false;
        bool ShadowNearCap = false;
        switch (Key.Shader)
        {
            case PipelineShader::TriFull:
            case PipelineShader::ShadowDepth:
                break;
            case PipelineShader::TriOpaque:
                FragmentSlot = Multiview ? ShaderSlot::FsOpaqueMultiview : ShaderSlot::FsOpaque;
                break;
            case PipelineShader::TriSimple:
                FragmentSlot = Multiview ? ShaderSlot::FsSimpleMultiview : ShaderSlot::FsSimple;
                break;
            case PipelineShader::TriSimpleOpaque:
                FragmentSlot = Multiview ? ShaderSlot::FsSimpleOpaqueMultiview : ShaderSlot::FsSimpleOpaque;
                break;
            case PipelineShader::MeshFull:
                IsMesh = true;
                VertexSlot = Multiview ? ShaderSlot::VsMeshMultiview : ShaderSlot::VsMesh;
                break;
            case PipelineShader::MeshOpaque:
                IsMesh = true;
                VertexSlot = Multiview ? ShaderSlot::VsMeshMultiview : ShaderSlot::VsMesh;
                FragmentSlot = Multiview ? ShaderSlot::FsOpaqueMultiview : ShaderSlot::FsOpaque;
                break;
            case PipelineShader::MeshSimple:
                IsMesh = true;
                VertexSlot = Multiview ? ShaderSlot::VsMeshSimpleMultiview : ShaderSlot::VsMeshSimple;
                FragmentSlot = Multiview ? ShaderSlot::FsSimpleMultiview : ShaderSlot::FsSimple;
                break;
            case PipelineShader::MeshSimpleOpaque:
                IsMesh = true;
                VertexSlot = Multiview ? ShaderSlot::VsMeshSimpleMultiview : ShaderSlot::VsMeshSimple;
                FragmentSlot = Multiview ? ShaderSlot::FsSimpleOpaqueMultiview : ShaderSlot::FsSimpleOpaque;
                break;
            case PipelineShader::TerrainFull:
            case PipelineShader::TerrainDepth:
                IsTerrain = true;
                break;
            case PipelineShader::TerrainOpaque:
                IsTerrain = true;
                FragmentSlot = Multiview ? ShaderSlot::FsOpaqueMultiview : ShaderSlot::FsOpaque;
                break;
            case PipelineShader::TerrainSimpleOpaque:
                IsTerrain = true;
                FragmentSlot = Multiview ? ShaderSlot::FsSimpleOpaqueMultiview : ShaderSlot::FsSimpleOpaque;
                break;
            case PipelineShader::ShadowNearCap:
                IsShadowVolume = true;
                ShadowNearCap = true;
                VertexSlot = Multiview ? ShaderSlot::VsShadowMultiview : ShaderSlot::VsShadow;
                FragmentSlot = Multiview ? ShaderSlot::FsShadowMultiview : ShaderSlot::FsShadow;
                break;
            case PipelineShader::ShadowVolume:
                IsShadowVolume = true;
                VertexSlot = Multiview ? ShaderSlot::VsShadowMultiview : ShaderSlot::VsShadow;
                FragmentSlot = Multiview ? ShaderSlot::FsShadowMultiview : ShaderSlot::FsShadow;
                break;
        }

        SDL_GPUShader* VertexShader = EngineShader(VertexSlot);
        SDL_GPUShader* FragmentShader = EngineShader(FragmentSlot);
        if (!VertexShader || !FragmentShader)
            return nullptr;

        SDL_GPUColorTargetDescription ColorTarget{};
        ColorTarget.format = Key.ColorFormat;
        ColorTarget.blend_state.enable_color_write_mask = true;
        ColorTarget.blend_state.color_write_mask = 0xF;
        ColorTarget.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        ColorTarget.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        ColorTarget.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        ColorTarget.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        ColorTarget.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        ColorTarget.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        switch (Key.Blend)
        {
            case PipelineBlend::Opaque:
                ColorTarget.blend_state.enable_blend = false;
                break;
            case PipelineBlend::Alpha:
                ColorTarget.blend_state.enable_blend = true;
                break;
            case PipelineBlend::Additive:
                ColorTarget.blend_state.enable_blend = true;
                ColorTarget.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
                ColorTarget.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
                break;
            case PipelineBlend::Ghost0:
                ColorTarget.blend_state.enable_blend = true;
                ColorTarget.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
                ColorTarget.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
                ColorTarget.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
                ColorTarget.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
                break;
            case PipelineBlend::Ghost1:
                ColorTarget.blend_state.enable_blend = true;
                ColorTarget.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_COLOR;
                ColorTarget.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_COLOR;
                ColorTarget.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_DST_COLOR;
                ColorTarget.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_SRC_COLOR;
                break;
            case PipelineBlend::Ghost2:
                ColorTarget.blend_state.enable_blend = true;
                ColorTarget.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_COLOR;
                ColorTarget.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
                ColorTarget.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_SRC_COLOR;
                ColorTarget.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
                break;
            case PipelineBlend::Ghost3:
                ColorTarget.blend_state.enable_blend = true;
                ColorTarget.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
                ColorTarget.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
                ColorTarget.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
                ColorTarget.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
                break;
            case PipelineBlend::Ghost4:
                ColorTarget.blend_state.enable_blend = true;
                ColorTarget.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_COLOR;
                ColorTarget.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_COLOR;
                ColorTarget.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_SRC_COLOR;
                ColorTarget.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_DST_COLOR;
                break;
            case PipelineBlend::ColorWriteOff:
                ColorTarget.blend_state.enable_blend = false;
                ColorTarget.blend_state.color_write_mask = 0;
                break;
        }

        SDL_GPUVertexBufferDescription Buffers[2]{};
        SDL_GPUVertexAttribute Attributes[15]{};
        Uint32 BufferCount = 1;
        Uint32 AttributeCount = 15;
        if (IsShadowVolume)
        {
            Buffers[0] = {0, sizeof(float) * 3, SDL_GPU_VERTEXINPUTRATE_VERTEX, 0};
            Attributes[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, 0};
            AttributeCount = 1;
        }
        else if (IsMesh)
        {
            BufferCount = 2;
            Buffers[0] = {0, sizeof(GpuMeshVertex), SDL_GPU_VERTEXINPUTRATE_VERTEX, 0};
            Buffers[1] = {1, sizeof(GpuMeshInstance), SDL_GPU_VERTEXINPUTRATE_INSTANCE, 0};
            const Uint32 VertexOffsets[4]{offsetof(GpuMeshVertex, Position), offsetof(GpuMeshVertex, Normal),
                                          offsetof(GpuMeshVertex, Color), offsetof(GpuMeshVertex, Uv)};
            const SDL_GPUVertexElementFormat VertexFormats[4]{
                SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
                SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2};
            for (Uint32 Location = 0; Location < 15; ++Location)
            {
                Attributes[Location].location = Location;
                Attributes[Location].buffer_slot = Location < 4 ? 0 : 1;
                Attributes[Location].format =
                    Location < 4 ? VertexFormats[Location] : SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4;
                Attributes[Location].offset =
                    Location < 4 ? VertexOffsets[Location] : (Location - 4) * static_cast<Uint32>(sizeof(float) * 4);
            }
        }
        else
        {
            Attributes[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(GpuVertex, X)};
            Attributes[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(GpuVertex, Nx)};
            Attributes[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(GpuVertex, R)};
            Attributes[3] = {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(GpuVertex, U)};
            Attributes[4] = {4, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(GpuVertex, BoxTrR)};
            Attributes[5] = {5, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(GpuVertex, BoxBrR)};
            Attributes[6] = {6, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(GpuVertex, BoxBlR)};
            for (Uint32 Stage = 0; Stage < 7; ++Stage)
            {
                Attributes[7 + Stage] = {
                    7 + Stage, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,
                    static_cast<Uint32>(offsetof(GpuVertex, AuxiliaryUvs) + Stage * sizeof(float) * 2)};
            }
            Attributes[14] = {14, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(GpuVertex, CubeDirection)};
            if (IsTerrain)
            {
                BufferCount = 2;
                Buffers[0] = {0, sizeof(TerrainVertex), SDL_GPU_VERTEXINPUTRATE_VERTEX, 0};
                Buffers[1] = {1, sizeof(GpuVertex), SDL_GPU_VERTEXINPUTRATE_INSTANCE, 0};
                for (SDL_GPUVertexAttribute& Attribute : Attributes)
                    Attribute.buffer_slot = 1;
                Attributes[0].buffer_slot = 0;
                Attributes[0].offset = offsetof(TerrainVertex, Position);
                Attributes[1].buffer_slot = 0;
                Attributes[1].offset = offsetof(TerrainVertex, Normal);
                Attributes[3].buffer_slot = 0;
                Attributes[3].offset = offsetof(TerrainVertex, Uv);
            }
            else
            {
                Buffers[0] = {0, sizeof(GpuVertex), SDL_GPU_VERTEXINPUTRATE_VERTEX, 0};
            }
        }

        SDL_GPUGraphicsPipelineCreateInfo Info{};
        Info.vertex_shader = VertexShader;
        Info.fragment_shader = FragmentShader;
        Info.vertex_input_state.vertex_buffer_descriptions = Buffers;
        Info.vertex_input_state.num_vertex_buffers = BufferCount;
        Info.vertex_input_state.vertex_attributes = Attributes;
        Info.vertex_input_state.num_vertex_attributes = AttributeCount;
        Info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        Info.rasterizer_state.fill_mode = Key.Wireframe ? SDL_GPU_FILLMODE_LINE : SDL_GPU_FILLMODE_FILL;
        Info.rasterizer_state.cull_mode = Key.CullBack ? SDL_GPU_CULLMODE_BACK : SDL_GPU_CULLMODE_NONE;
        Info.rasterizer_state.front_face =
            Key.ClockwiseFront ? SDL_GPU_FRONTFACE_CLOCKWISE : SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
        Info.rasterizer_state.enable_depth_clip = Key.DepthClip;
        if (ShadowNearCap)
        {
            Info.rasterizer_state.enable_depth_bias = true;
            Info.rasterizer_state.depth_bias_constant_factor = 16.0f;
        }
        Info.multisample_state.sample_count = Key.SampleCount;
        Info.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
        Info.depth_stencil_state.enable_depth_test = Key.DepthTest;
        Info.depth_stencil_state.enable_depth_write = Key.DepthWrite;
        switch (Key.Stencil)
        {
            case PipelineStencilMode::None:
                Info.depth_stencil_state.enable_stencil_test = false;
                break;
            case PipelineStencilMode::ReflectionWrite:
                Info.depth_stencil_state.enable_stencil_test = true;
                Info.depth_stencil_state.compare_mask = 0xFF;
                Info.depth_stencil_state.write_mask = 0xFF;
                Info.depth_stencil_state.front_stencil_state = {SDL_GPU_STENCILOP_KEEP, SDL_GPU_STENCILOP_REPLACE,
                                                                SDL_GPU_STENCILOP_KEEP, SDL_GPU_COMPAREOP_ALWAYS};
                Info.depth_stencil_state.back_stencil_state = Info.depth_stencil_state.front_stencil_state;
                break;
            case PipelineStencilMode::ReflectionTest:
                Info.depth_stencil_state.enable_stencil_test = true;
                Info.depth_stencil_state.compare_mask = 0xFF;
                Info.depth_stencil_state.write_mask = 0;
                Info.depth_stencil_state.front_stencil_state = {SDL_GPU_STENCILOP_KEEP, SDL_GPU_STENCILOP_KEEP,
                                                                SDL_GPU_STENCILOP_KEEP, SDL_GPU_COMPAREOP_EQUAL};
                Info.depth_stencil_state.back_stencil_state = Info.depth_stencil_state.front_stencil_state;
                break;
            case PipelineStencilMode::ShadowVolumeCount:
                Info.depth_stencil_state.enable_stencil_test = true;
                Info.depth_stencil_state.compare_mask = 0xFF;
                Info.depth_stencil_state.write_mask = 0xFF;
                Info.depth_stencil_state.front_stencil_state = {SDL_GPU_STENCILOP_KEEP, SDL_GPU_STENCILOP_KEEP,
                                                                SDL_GPU_STENCILOP_INCREMENT_AND_WRAP,
                                                                SDL_GPU_COMPAREOP_ALWAYS};
                Info.depth_stencil_state.back_stencil_state = {SDL_GPU_STENCILOP_KEEP, SDL_GPU_STENCILOP_KEEP,
                                                               SDL_GPU_STENCILOP_DECREMENT_AND_WRAP,
                                                               SDL_GPU_COMPAREOP_ALWAYS};
                break;
            case PipelineStencilMode::ShadowOverlayTest:
                Info.depth_stencil_state.enable_stencil_test = true;
                Info.depth_stencil_state.compare_mask = 0xFF;
                Info.depth_stencil_state.write_mask = 0;
                Info.depth_stencil_state.front_stencil_state = {SDL_GPU_STENCILOP_KEEP, SDL_GPU_STENCILOP_KEEP,
                                                                SDL_GPU_STENCILOP_KEEP,
                                                                SDL_GPU_COMPAREOP_LESS_OR_EQUAL};
                Info.depth_stencil_state.back_stencil_state = Info.depth_stencil_state.front_stencil_state;
                break;
        }
        Info.target_info.num_color_targets = 1;
        Info.target_info.color_target_descriptions = &ColorTarget;
        Info.target_info.depth_stencil_format = Key.DepthFormat;
        Info.target_info.has_depth_stencil_target = true;
        Info.target_info.view_mask = Key.ViewMask;
        Info.target_info.enable_foveation = Key.EnableFoveation;

        SDL_GPUGraphicsPipeline* Pipeline = SDL_CreateGPUGraphicsPipeline(GpuDevice_, &Info);
        if (!Pipeline)
        {
            DBC_LOG_ERROR("SDL_CreateGPUGraphicsPipeline failed: {}", SDL_GetError());
            return nullptr;
        }
        Pipelines_.emplace(Key, Pipeline);
        return Pipeline;
    }

    [[nodiscard]] bool GraphicsDeviceSystem::CreateGpuPipeline()
    {
        if (!GpuDevice_ || !Kernel_.Core().Window())
        {
            return false;
        }
        QueryCapabilities();

        const SDL_GPUTextureUsageFlags DepthUsage =
            static_cast<SDL_GPUTextureUsageFlags>(SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
        GpuDepthFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
        GpuStencilSupported_ = false;
        constexpr SDL_GPUTextureFormat StencilCandidates[]{
            SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT,
            SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT,
        };
        for (SDL_GPUTextureFormat Candidate : StencilCandidates)
        {
            if (SDL_GPUTextureSupportsFormat(GpuDevice_, Candidate, SDL_GPU_TEXTURETYPE_2D, DepthUsage))
            {
                GpuDepthFormat_ = Candidate;
                GpuStencilSupported_ = true;
                break;
            }
        }
        if (GpuDepthFormat_ == SDL_GPU_TEXTUREFORMAT_INVALID)
        {
            constexpr SDL_GPUTextureFormat DepthCandidates[]{
                SDL_GPU_TEXTUREFORMAT_D32_FLOAT,
                SDL_GPU_TEXTUREFORMAT_D24_UNORM,
                SDL_GPU_TEXTUREFORMAT_D16_UNORM,
            };
            for (SDL_GPUTextureFormat Candidate : DepthCandidates)
            {
                if (SDL_GPUTextureSupportsFormat(GpuDevice_, Candidate, SDL_GPU_TEXTURETYPE_2D, DepthUsage))
                {
                    GpuDepthFormat_ = Candidate;
                    break;
                }
            }
        }
        if (GpuDepthFormat_ == SDL_GPU_TEXTUREFORMAT_INVALID)
        {
            DBC_LOG_ERROR("No compatible GPU depth format found for this device.");
            return false;
        }

        GpuColorFormat_ = SDL_GetGPUSwapchainTextureFormat(GpuDevice_, Kernel_.Core().Window());

        // Warm only the core universal pipelines at startup; every other variant compiles lazily on demand.
        PipelineKey CoreKey{};
        CoreKey.ColorFormat = GpuColorFormat_;
        CoreKey.DepthFormat = GpuDepthFormat_;
        CoreKey.Shader = PipelineShader::TriFull;
        GpuPipeline_ = GetPipeline(CoreKey);
        if (!GpuPipeline_)
            return false;
        CoreKey.Shader = PipelineShader::TriSimpleOpaque;
        if (!GetPipeline(CoreKey))
            return false;
        CoreKey.Shader = PipelineShader::TriSimple;
        if (!GetPipeline(CoreKey))
            return false;
        CoreKey.DepthWrite = false;
        if (!GetPipeline(CoreKey))
            return false;
        CoreKey.Blend = PipelineBlend::Alpha;
        if (!GetPipeline(CoreKey))
            return false;
        if (!MeshPipeline(true, false, true, true) || !TerrainPipeline(false, true, true))
            return false;

        SDL_GPUSamplerCreateInfo SamplerInfo{};
        SamplerInfo.min_filter = SDL_GPU_FILTER_LINEAR;
        SamplerInfo.mag_filter = SDL_GPU_FILTER_LINEAR;
        SamplerInfo.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
        SamplerInfo.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        SamplerInfo.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        SamplerInfo.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        SamplerInfo.compare_op = SDL_GPU_COMPAREOP_NEVER;
        SamplerInfo.min_lod = 0.0f;
        SamplerInfo.max_lod = 16.0f;
        SamplerInfo.props = 0;
        GpuSampler_ = SDL_CreateGPUSampler(GpuDevice_, &SamplerInfo);
        SDL_GPUSamplerCreateInfo NearestInfo = SamplerInfo;
        NearestInfo.min_filter = SDL_GPU_FILTER_NEAREST;
        NearestInfo.mag_filter = SDL_GPU_FILTER_NEAREST;
        NearestInfo.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
        GpuSamplerNearest_ = SDL_CreateGPUSampler(GpuDevice_, &NearestInfo);
        constexpr std::array<SDL_GPUSamplerAddressMode, 3> AddressModes{
            SDL_GPU_SAMPLERADDRESSMODE_REPEAT,
            SDL_GPU_SAMPLERADDRESSMODE_MIRRORED_REPEAT,
            SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
        };
        for (int Address = 0; Address < 3; ++Address)
        {
            for (int Filter = 0; Filter < 2; ++Filter)
            {
                for (int Mip = 0; Mip < 3; ++Mip)
                {
                    SDL_GPUSamplerCreateInfo SurfaceInfo = SamplerInfo;
                    SurfaceInfo.address_mode_u = AddressModes[Address];
                    SurfaceInfo.address_mode_v = AddressModes[Address];
                    SurfaceInfo.address_mode_w = AddressModes[Address];
                    SurfaceInfo.min_filter = Filter != 0 ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
                    SurfaceInfo.mag_filter = Filter != 0 ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
                    SurfaceInfo.mipmap_mode =
                        Mip == 2 ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
                    if (Mip == 0)
                        SurfaceInfo.max_lod = 0.0f;
                    const size_t Index = static_cast<size_t>(Address * 6 + Filter * 3 + Mip);
                    GpuSurfaceSamplers_[Index] = SDL_CreateGPUSampler(GpuDevice_, &SurfaceInfo);
                }
            }
        }
        if (!GpuSampler_ || !GpuSamplerNearest_ ||
            std::any_of(GpuSurfaceSamplers_.begin(), GpuSurfaceSamplers_.end(),
                        [](SDL_GPUSampler* Sampler) { return Sampler == nullptr; }))
        {
            DBC_LOG_ERROR("SDL_CreateGPUSampler failed: {}", SDL_GetError());
            return false;
        }
        return true;
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::EffectPipeline(int EffectId, bool Transparent, bool AlphaDepthWrite,
                                                                  bool Additive, bool Wireframe, bool DepthTest,
                                                                  bool DepthWrite, bool StencilTest)
    {
        const auto It = Effects_.find(EffectId);
        if (It == Effects_.end() || !GpuDevice_)
            return nullptr;
        if (StencilTest && !GpuStencilSupported_)
            return nullptr;
        EffectResource& Effect = It->second;
        const auto TechniqueIt = Effect.Techniques.find(Effect.CurrentTechnique);
        if (TechniqueIt == Effect.Techniques.end())
            return nullptr;
        EffectTechnique& Technique = TechniqueIt->second;
        const int BlendIndex = Additive ? 3 : (Transparent ? 2 : (AlphaDepthWrite ? 1 : 0));
        const std::size_t PipelineIndex = static_cast<std::size_t>(
            BlendIndex + (Wireframe ? 4 : 0) + (DepthWrite ? 8 : 0) + (DepthTest ? 16 : 0) + (StencilTest ? 32 : 0));
        if (Technique.Pipelines[PipelineIndex])
            return Technique.Pipelines[PipelineIndex];

        if (!Technique.VertexShader)
            Technique.VertexShader = CreateGpuShader(Technique.Vertex, SDL_GPU_SHADERSTAGE_VERTEX);
        if (!Technique.FragmentShader)
            Technique.FragmentShader = CreateGpuShader(Technique.Fragment, SDL_GPU_SHADERSTAGE_FRAGMENT);
        if (!Technique.VertexShader || !Technique.FragmentShader)
        {
            if (!Effect.PipelineFailureReported)
                DBC_LOG_ERROR("effect shader creation failed ({}): {}", Effect.ManifestPath, SDL_GetError());
            Effect.PipelineFailureReported = true;
            return nullptr;
        }

        SDL_GPUGraphicsPipeline* Created = CreateEffectPipelineVariant(
            Technique.VertexShader, Technique.FragmentShader, BlendIndex, Wireframe, DepthTest, DepthWrite,
            StencilTest);
        if (!Created)
        {
            if (!Effect.PipelineFailureReported)
                DBC_LOG_ERROR("effect pipeline creation failed ({}): {}", Effect.ManifestPath, SDL_GetError());
            Effect.PipelineFailureReported = true;
            return nullptr;
        }
        Effect.PipelineFailureReported = false;
        Technique.Pipelines[PipelineIndex] = Created;
        return Created;
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::CreateEffectPipelineVariant(SDL_GPUShader* VertexShader,
                                                                               SDL_GPUShader* FragmentShader, int Blend,
                                                                               bool Wireframe, bool DepthTest,
                                                                               bool DepthWrite, bool StencilTest)
    {
        if (!GpuDevice_ || GpuColorFormat_ == SDL_GPU_TEXTUREFORMAT_INVALID ||
            GpuDepthFormat_ == SDL_GPU_TEXTUREFORMAT_INVALID)
            return nullptr;

        SDL_GPUColorTargetDescription ColorTarget{};
        ColorTarget.format = GpuColorFormat_;
        ColorTarget.blend_state.enable_blend = Blend != 0;
        ColorTarget.blend_state.enable_color_write_mask = true;
        ColorTarget.blend_state.color_write_mask = 0xF;
        ColorTarget.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        ColorTarget.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        ColorTarget.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        ColorTarget.blend_state.dst_color_blendfactor =
            Blend == 3 ? SDL_GPU_BLENDFACTOR_ONE : SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        ColorTarget.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        ColorTarget.blend_state.dst_alpha_blendfactor =
            Blend == 3 ? SDL_GPU_BLENDFACTOR_ONE : SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;

        SDL_GPUVertexBufferDescription VertexBuffer{};
        VertexBuffer.slot = 0;
        VertexBuffer.pitch = sizeof(GpuVertex);
        VertexBuffer.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;

        SDL_GPUVertexAttribute Attributes[7]{};
        Attributes[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(GpuVertex, X)};
        Attributes[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(GpuVertex, Nx)};
        Attributes[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(GpuVertex, R)};
        Attributes[3] = {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(GpuVertex, U)};
        Attributes[4] = {4, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(GpuVertex, BoxTrR)};
        Attributes[5] = {5, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(GpuVertex, BoxBrR)};
        Attributes[6] = {6, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(GpuVertex, BoxBlR)};

        SDL_GPUGraphicsPipelineCreateInfo Variant{};
        Variant.vertex_shader = VertexShader;
        Variant.fragment_shader = FragmentShader;
        Variant.vertex_input_state.vertex_buffer_descriptions = &VertexBuffer;
        Variant.vertex_input_state.num_vertex_buffers = 1;
        Variant.vertex_input_state.vertex_attributes = Attributes;
        Variant.vertex_input_state.num_vertex_attributes = 7;
        Variant.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        Variant.rasterizer_state.fill_mode = Wireframe ? SDL_GPU_FILLMODE_LINE : SDL_GPU_FILLMODE_FILL;
        Variant.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        Variant.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
        Variant.rasterizer_state.enable_depth_clip = true;
        Variant.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
        Variant.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
        Variant.depth_stencil_state.enable_depth_test = DepthTest;
        Variant.depth_stencil_state.enable_depth_write = DepthWrite;
        Variant.depth_stencil_state.enable_stencil_test = StencilTest;
        if (StencilTest)
        {
            Variant.depth_stencil_state.compare_mask = 0xFF;
            Variant.depth_stencil_state.write_mask = 0;
            Variant.depth_stencil_state.front_stencil_state = {SDL_GPU_STENCILOP_KEEP, SDL_GPU_STENCILOP_KEEP,
                                                               SDL_GPU_STENCILOP_KEEP, SDL_GPU_COMPAREOP_EQUAL};
            Variant.depth_stencil_state.back_stencil_state = Variant.depth_stencil_state.front_stencil_state;
        }
        Variant.target_info.num_color_targets = 1;
        Variant.target_info.color_target_descriptions = &ColorTarget;
        Variant.target_info.depth_stencil_format = GpuDepthFormat_;
        Variant.target_info.has_depth_stencil_target = true;

        return SDL_CreateGPUGraphicsPipeline(GpuDevice_, &Variant);
    }

    bool GraphicsDeviceSystem::EnsureStencilPipelines()
    {
        if (!GpuDevice_ || !GpuStencilSupported_)
            return false;
        // Lazily compiles only the 5 stencil pipelines without stalling or tearing down existing resources.
        return ReflectionMaskPipeline() != nullptr && ShadowDepthPipeline() != nullptr &&
               ShadowNearCapPipeline() != nullptr && ShadowVolumePipeline() != nullptr &&
               ShadowOverlayPipeline() != nullptr;
    }

    [[nodiscard]] bool GraphicsDeviceSystem::EnsureGpuCaptureTarget(Uint32 Width, Uint32 Height)
    {
        if (!GpuDevice_ || Width == 0 || Height == 0)
        {
            return false;
        }
        if (GpuCaptureTexture_ && GpuFinalColorTexture_ && GpuCaptureWidth_ == Width && GpuCaptureHeight_ == Height)
        {
            return true;
        }
        if (GpuCaptureTexture_)
        {
            SDL_ReleaseGPUTexture(GpuDevice_, GpuCaptureTexture_);
            GpuCaptureTexture_ = nullptr;
        }
        if (GpuFinalColorTexture_)
        {
            SDL_ReleaseGPUTexture(GpuDevice_, GpuFinalColorTexture_);
            GpuFinalColorTexture_ = nullptr;
        }

        GpuCaptureFormat_ = GpuColorFormat_;

        SDL_GPUTextureCreateInfo Info{};
        Info.type = SDL_GPU_TEXTURETYPE_2D;
        Info.format = GpuCaptureFormat_;
        Info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        Info.width = Width;
        Info.height = Height;
        Info.layer_count_or_depth = 1;
        Info.num_levels = 1;
        Info.sample_count = SDL_GPU_SAMPLECOUNT_1;

        GpuCaptureTexture_ = SDL_CreateGPUTexture(GpuDevice_, &Info);
        GpuFinalColorTexture_ = SDL_CreateGPUTexture(GpuDevice_, &Info);
        if (!GpuCaptureTexture_ || !GpuFinalColorTexture_)
        {
            DBC_LOG_ERROR("EnsureGpuCaptureTarget failed ({}x{}): {}", Width, Height, SDL_GetError());
            if (GpuCaptureTexture_)
            {
                SDL_ReleaseGPUTexture(GpuDevice_, GpuCaptureTexture_);
                GpuCaptureTexture_ = nullptr;
            }
            if (GpuFinalColorTexture_)
            {
                SDL_ReleaseGPUTexture(GpuDevice_, GpuFinalColorTexture_);
                GpuFinalColorTexture_ = nullptr;
            }
            return false;
        }

        GpuCaptureWidth_ = Width;
        GpuCaptureHeight_ = Height;
        return true;
    }

    [[nodiscard]] bool GraphicsDeviceSystem::RecordFinalColorScale(SDL_GPUCommandBuffer* Cmd, SDL_GPUTexture* Source,
                                                                   SDL_GPUTexture* Destination, Uint32 DstX,
                                                                   Uint32 DstY, Uint32 DstW, Uint32 DstH, float Red,
                                                                   float Green, float Blue, bool Clear)
    {
        if (!GpuDevice_ || !Cmd || !Source || !Destination || !GpuSamplerNearest_ || DstW == 0 || DstH == 0)
            return false;
        if (!FinalColorTransferPipeline_)
        {
            FinalColorTransferPipeline_ = CreateTransferPipeline(GpuColorFormat_);
            if (!FinalColorTransferPipeline_)
            {
                DBC_LOG_ERROR("Final color transfer pipeline creation failed: {}", SDL_GetError());
                return false;
            }
        }
        SDL_GPUColorTargetInfo Color{};
        Color.texture = Destination;
        Color.clear_color = SDL_FColor{0.0f, 0.0f, 0.0f, 1.0f};
        Color.load_op = Clear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_DONT_CARE;
        Color.store_op = SDL_GPU_STOREOP_STORE;
        BeginPassTiming(Cmd, "FinalColorScale");
        SDL_GPURenderPass* Pass = SDL_BeginGPURenderPass(Cmd, &Color, 1, nullptr);
        if (!Pass)
        {
            CancelPassTiming(Cmd);
            DBC_LOG_ERROR("Final color transform pass failed: {}", SDL_GetError());
            return false;
        }
        SDL_BindGPUGraphicsPipeline(Pass, FinalColorTransferPipeline_);
        const SDL_GPUViewport Viewport{static_cast<float>(DstX), static_cast<float>(DstY), static_cast<float>(DstW),
                                       static_cast<float>(DstH), 0.0f, 1.0f};
        SDL_SetGPUViewport(Pass, &Viewport);
        const bool Srgb = IsSrgbFormat(GpuColorFormat_);
        const std::array<float, 8> Uniforms{Red, Green, Blue, Srgb ? 1.0f : 0.0f, Srgb ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f};
        SDL_PushGPUFragmentUniformData(Cmd, 0, Uniforms.data(), sizeof(Uniforms));
        const SDL_GPUTextureSamplerBinding Binding{Source, Clear ? GpuSampler_ : GpuSamplerNearest_};
        SDL_BindGPUFragmentSamplers(Pass, 0, &Binding, 1);
        SDL_DrawGPUPrimitives(Pass, 3, 1, 0, 0);
        SDL_EndGPURenderPass(Pass);
        return true;
    }

    [[nodiscard]] bool GraphicsDeviceSystem::EnsureGpuDepthTarget(Uint32 Width, Uint32 Height, int Index,
                                                                  bool NeedsStore)
    {
        if (Index < 0 || Index > 1)
            return false;
        if (!GpuDevice_ || GpuDepthFormat_ == SDL_GPU_TEXTUREFORMAT_INVALID || Width == 0 || Height == 0)
            return false;

        if (!NeedsStore)
        {
            if (GpuDepthTexture_[Index] && GpuDepthWidth_[Index] == Width && GpuDepthHeight_[Index] == Height)
                return true;
            if (GpuDepthTexture_[Index])
            {
                SDL_ReleaseGPUTexture(GpuDevice_, GpuDepthTexture_[Index]);
                GpuDepthTexture_[Index] = nullptr;
            }
            const bool Transient = Capabilities_.TransientTextures;
            GpuDepthTexture_[Index] = CreateDepthStencilTexture(Width, Height, GpuDepthFormat_, 1,
                                                                SDL_GPU_SAMPLECOUNT_1, Transient, false);
            if (!GpuDepthTexture_[Index] && Transient)
            {
                GpuDepthTexture_[Index] = CreateDepthStencilTexture(Width, Height, GpuDepthFormat_, 1,
                                                                    SDL_GPU_SAMPLECOUNT_1, false, false);
                GpuDepthIsTransient_[Index] = false;
            }
            else
            {
                GpuDepthIsTransient_[Index] = Transient;
            }
            if (!GpuDepthTexture_[Index])
            {
                DBC_LOG_ERROR("SDL_CreateGPUTexture(depth[{}]) failed: {}", Index, SDL_GetError());
                GpuDepthWidth_[Index] = 0;
                GpuDepthHeight_[Index] = 0;
                return false;
            }
            GpuDepthWidth_[Index] = Width;
            GpuDepthHeight_[Index] = Height;
            return true;
        }

        // If default depth is non-transient, it is already storable.
        if (!Capabilities_.TransientTextures)
            return EnsureGpuDepthTarget(Width, Height, Index, false);

        if (GpuStorableDepthTexture_[Index] && GpuStorableDepthWidth_[Index] == Width &&
            GpuStorableDepthHeight_[Index] == Height)
            return true;
        if (GpuStorableDepthTexture_[Index])
        {
            SDL_ReleaseGPUTexture(GpuDevice_, GpuStorableDepthTexture_[Index]);
            GpuStorableDepthTexture_[Index] = nullptr;
        }
        GpuStorableDepthTexture_[Index] =
            CreateDepthStencilTexture(Width, Height, GpuDepthFormat_, 1, SDL_GPU_SAMPLECOUNT_1, false, false);
        if (!GpuStorableDepthTexture_[Index])
        {
            DBC_LOG_ERROR("SDL_CreateGPUTexture(storable depth[{}]) failed: {}", Index, SDL_GetError());
            GpuStorableDepthWidth_[Index] = 0;
            GpuStorableDepthHeight_[Index] = 0;
            return false;
        }
        GpuStorableDepthWidth_[Index] = Width;
        GpuStorableDepthHeight_[Index] = Height;
        return true;
    }

    SDL_GPUTexture* GraphicsDeviceSystem::GpuDepthTextureForPass(int Index, bool NeedsStore) const
    {
        if (Index < 0 || Index > 1)
            return nullptr;
        if (NeedsStore && Capabilities_.TransientTextures)
            return GpuStorableDepthTexture_[Index];
        return GpuDepthTexture_[Index];
    }

    SDL_GPUTexture* GraphicsDeviceSystem::ResolveDepthTargetForPass(SDL_GPUTexture* Depth, Uint32 Width, Uint32 Height,
                                                                    bool NeedsStore)
    {
        if (!NeedsStore || !Depth)
            return Depth;
        // Never allow STORE/LOAD across render passes on a transient (memoryless) depth attachment.
        for (int Index = 0; Index < 2; ++Index)
        {
            if (GpuDepthIsTransient_[Index] && Depth == GpuDepthTexture_[Index])
            {
                if (!EnsureGpuDepthTarget(Width, Height, Index, true))
                    return nullptr;
                return GpuStorableDepthTexture_[Index];
            }
        }
        return Depth;
    }

    [[nodiscard]] bool GraphicsDeviceSystem::EnsureGpuVertexBufferBytes(Uint32 TotalBytes)
    {
        if (!GpuDevice_)
            return false;
        if (TotalBytes == 0)
            return true;
        if (TotalBytes <= GpuVertexBufferBytes_ && GpuVertexBuffer_ && GpuTransferBuffer_)
            return true;

        constexpr Uint32 MinBytes = 65536u * static_cast<Uint32>(sizeof(GpuVertex));
        Uint32 NewBytes = std::max(MinBytes, GpuVertexBufferBytes_);
        while (NewBytes < TotalBytes)
            NewBytes = NewBytes > std::numeric_limits<Uint32>::max() / 2 ? TotalBytes : NewBytes * 2;

        if (GpuTransferBuffer_)
        {
            SDL_ReleaseGPUTransferBuffer(GpuDevice_, GpuTransferBuffer_);
            GpuTransferBuffer_ = nullptr;
        }
        if (GpuVertexBuffer_)
        {
            SDL_ReleaseGPUBuffer(GpuDevice_, GpuVertexBuffer_);
            GpuVertexBuffer_ = nullptr;
        }

        SDL_GPUBufferCreateInfo BufferInfo{};
        BufferInfo.usage = SDL_GPU_BUFFERUSAGE_VERTEX | SDL_GPU_BUFFERUSAGE_INDEX;
        BufferInfo.size = NewBytes;
        BufferInfo.props = 0;
        GpuVertexBuffer_ = SDL_CreateGPUBuffer(GpuDevice_, &BufferInfo);
        if (!GpuVertexBuffer_)
        {
            DBC_LOG_ERROR("SDL_CreateGPUBuffer failed: {}", SDL_GetError());
            GpuVertexBufferBytes_ = 0;
            GpuVertexCapacity_ = 0;
            return false;
        }

        SDL_GPUTransferBufferCreateInfo TransferInfo{};
        TransferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        TransferInfo.size = NewBytes;
        TransferInfo.props = 0;
        GpuTransferBuffer_ = SDL_CreateGPUTransferBuffer(GpuDevice_, &TransferInfo);
        if (!GpuTransferBuffer_)
        {
            DBC_LOG_ERROR("SDL_CreateGPUTransferBuffer failed: {}", SDL_GetError());
            SDL_ReleaseGPUBuffer(GpuDevice_, GpuVertexBuffer_);
            GpuVertexBuffer_ = nullptr;
            GpuVertexBufferBytes_ = 0;
            GpuVertexCapacity_ = 0;
            return false;
        }

        GpuVertexBufferBytes_ = NewBytes;
        GpuVertexCapacity_ = NewBytes / static_cast<Uint32>(sizeof(GpuVertex));
        return true;
    }

    [[nodiscard]] bool GraphicsDeviceSystem::EnsureGpuVertexCapacity(Uint32 VertexCount)
    {
        if (VertexCount == 0)
            return GpuDevice_ != nullptr;
        constexpr Uint32 MaximumVertices = std::numeric_limits<Uint32>::max() / sizeof(GpuVertex);
        if (VertexCount > MaximumVertices)
        {
            DBC_LOG_ERROR("GPU vertex buffer exceeds the SDL size limit");
            return false;
        }
        return EnsureGpuVertexBufferBytes(VertexCount * static_cast<Uint32>(sizeof(GpuVertex)));
    }

    [[nodiscard]] bool GraphicsDeviceSystem::BeginDynamicUpload(Uint32 TotalBytes, bool ManagedFrame,
                                                                DynamicBufferSlice& OutSlice)
    {
        OutSlice = {};
        if (!GpuDevice_ || TotalBytes == 0)
            return TotalBytes == 0;

        if (ManagedFrame && Capabilities_.PersistentMappedBuffers)
        {
            const Uint32 Slot = NextDynamicSlot_;
            NextDynamicSlot_ = (NextDynamicSlot_ + 1) % TimingSlots;
            WaitForDynamicSlot(static_cast<int>(Slot));
            if (!DynamicBuffers_[Slot] || DynamicCapacities_[Slot] < TotalBytes)
            {
                const Uint32 OldCapacity = DynamicCapacities_[Slot];
                if (DynamicBuffers_[Slot])
                {
                    SDL_ReleaseGPUBuffer(GpuDevice_, DynamicBuffers_[Slot]);
                    DynamicBuffers_[Slot] = nullptr;
                    DynamicMapped_[Slot] = nullptr;
                    DynamicCapacities_[Slot] = 0;
                }
                constexpr Uint32 MinBytes = 256u * 1024u;
                Uint32 NewBytes = std::max(MinBytes, OldCapacity);
                while (NewBytes < TotalBytes)
                    NewBytes = NewBytes > std::numeric_limits<Uint32>::max() / 2 ? TotalBytes : NewBytes * 2;
                const SDL_PropertiesID Props = SDL_CreateProperties();
                if (Props != 0 &&
                    SDL_SetBooleanProperty(Props, SDL_PROP_GPU_BUFFER_CREATE_PERSISTENT_MAP_BOOLEAN, true))
                {
                    SDL_GPUBufferCreateInfo Info{};
                    Info.usage = SDL_GPU_BUFFERUSAGE_VERTEX | SDL_GPU_BUFFERUSAGE_INDEX;
                    Info.size = NewBytes;
                    Info.props = Props;
                    DynamicBuffers_[Slot] = SDL_CreateGPUBuffer(GpuDevice_, &Info);
                    if (DynamicBuffers_[Slot])
                    {
                        DynamicMapped_[Slot] =
                            static_cast<std::byte*>(SDL_GetGPUBufferMappedPointer(GpuDevice_, DynamicBuffers_[Slot]));
                        if (DynamicMapped_[Slot])
                        {
                            DynamicCapacities_[Slot] = NewBytes;
                        }
                        else
                        {
                            SDL_ReleaseGPUBuffer(GpuDevice_, DynamicBuffers_[Slot]);
                            DynamicBuffers_[Slot] = nullptr;
                        }
                    }
                }
                if (Props != 0)
                    SDL_DestroyProperties(Props);
            }
            if (DynamicBuffers_[Slot] && DynamicMapped_[Slot])
            {
                ActiveDynamicSlot_ = static_cast<int>(Slot);
                OutSlice = {DynamicBuffers_[Slot], 0, DynamicMapped_[Slot], true};
                return true;
            }
            // Fall back transparently if persistent allocation failed.
            Capabilities_.PersistentMappedBuffers = false;
        }

        if (!EnsureGpuVertexBufferBytes(TotalBytes))
            return false;
        auto* Mapped = static_cast<std::byte*>(SDL_MapGPUTransferBuffer(GpuDevice_, GpuTransferBuffer_, true));
        if (!Mapped)
            return false;
        OutSlice = {GpuVertexBuffer_, 0, Mapped, false};
        return true;
    }

    void GraphicsDeviceSystem::UnmapDynamicUpload(DynamicBufferSlice& Slice)
    {
        if (!GpuDevice_ || Slice.Persistent || Slice.Unmapped || !GpuTransferBuffer_)
            return;
        SDL_UnmapGPUTransferBuffer(GpuDevice_, GpuTransferBuffer_);
        Slice.Unmapped = true;
    }

    [[nodiscard]] bool GraphicsDeviceSystem::FinishDynamicUpload(const DynamicBufferSlice& Slice, Uint32 WrittenBytes,
                                                                 SDL_GPUCommandBuffer* Cmd,
                                                                 SDL_GPUCopyPass* ExistingCopyPass)
    {
        if (!GpuDevice_ || WrittenBytes == 0)
            return true;
        if (Slice.Persistent)
            return SDL_FlushGPUBufferRange(GpuDevice_, Slice.Buffer, Slice.Offset, WrittenBytes);
        if (!Slice.Unmapped)
            SDL_UnmapGPUTransferBuffer(GpuDevice_, GpuTransferBuffer_);
        if (!Cmd)
            return false;
        SDL_GPUCopyPass* Copy = ExistingCopyPass ? ExistingCopyPass : SDL_BeginGPUCopyPass(Cmd);
        if (!Copy)
            return false;
        const SDL_GPUTransferBufferLocation Source{GpuTransferBuffer_, 0};
        const SDL_GPUBufferRegion Destination{Slice.Buffer, Slice.Offset, WrittenBytes};
        SDL_UploadToGPUBuffer(Copy, &Source, &Destination, true);
        if (!ExistingCopyPass)
            SDL_EndGPUCopyPass(Copy);
        return true;
    }

    void GraphicsDeviceSystem::DestroyGpuBackend()
    {
        if (GpuDevice_)
        {
            SDL_WaitForGPUIdle(GpuDevice_);
            SavePipelineCache();
        }
        ReleaseGpuPipelineResources();
        if (WhiteGpuTexture_ && GpuDevice_)
        {
            SDL_ReleaseGPUTexture(GpuDevice_, WhiteGpuTexture_);
            WhiteGpuTexture_ = nullptr;
        }
        if (WhiteCubeGpuTexture_ && GpuDevice_)
        {
            SDL_ReleaseGPUTexture(GpuDevice_, WhiteCubeGpuTexture_);
            WhiteCubeGpuTexture_ = nullptr;
        }
        if (WhiteTexture_)
        {
            SDL_DestroyTexture(WhiteTexture_);
            WhiteTexture_ = nullptr;
        }
        if (Renderer_)
        {
            SDL_DestroyRenderer(Renderer_);
            Renderer_ = nullptr;
        }
        if (GpuDevice_ && Kernel_.Core().Window())
        {
            SDL_ReleaseWindowFromGPUDevice(GpuDevice_, Kernel_.Core().Window());
        }
        if (GpuDevice_)
        {
            SDL_DestroyGPUDevice(GpuDevice_);
            GpuDevice_ = nullptr;
        }
        Capabilities_ = {};
        LastSavedPipelineCacheSize_ = 0;
    }

    void GraphicsDeviceSystem::SetDrawColorInt(int Packed)
    {
        if (!Renderer_)
            return;
        const Uint8 R = static_cast<Uint8>((Packed >> 16) & 0xFF);
        const Uint8 G = static_cast<Uint8>((Packed >> 8) & 0xFF);
        const Uint8 B = static_cast<Uint8>(Packed & 0xFF);
        SDL_SetRenderDrawColor(Renderer_, R, G, B, 255);
    }

    // -----------------------------------------------------------------------
    // Private helpers
    // -----------------------------------------------------------------------

    [[nodiscard]] std::vector<Uint8> GraphicsDeviceSystem::LoadFileBytes(const std::string& Path)
    {
        size_t Size = 0;
        void* Data = SDL_LoadFile(Path.c_str(), &Size);
        if (!Data || Size == 0)
        {
            if (Data)
            {
                SDL_free(Data);
            }
            return {};
        }
        std::vector<Uint8> Bytes(Size);
        SDL_memcpy(Bytes.data(), Data, Size);
        SDL_free(Data);
        return Bytes;
    }

    [[nodiscard]] SDL_GPUShaderFormat GraphicsDeviceSystem::NativeShaderFormat() const
    {
        if (GpuDevice_ && (SDL_GetGPUShaderFormats(GpuDevice_) & SDL_GPU_SHADERFORMAT_SPIRV) == 0)
            return SDL_GPU_SHADERFORMAT_MSL;
        return SDL_GPU_SHADERFORMAT_SPIRV;
    }

    [[nodiscard]] SDL_GPUShader* GraphicsDeviceSystem::CreateEngineShader(std::string_view Name,
                                                                          SDL_GPUShaderStage Stage, Uint32 NumSamplers,
                                                                          Uint32 NumUniformBuffers,
                                                                          std::string_view EntryPoint)
    {
        if (!GpuDevice_)
            return nullptr;
        const bool Msl = NativeShaderFormat() == SDL_GPU_SHADERFORMAT_MSL;
        const bool Vertex = Stage == SDL_GPU_SHADERSTAGE_VERTEX;
        const std::string Asset =
            "shaders/" + std::string(Name) + (Vertex ? ".vert" : ".frag") + (Msl ? ".msl" : ".spv");
        std::string Path, Error;
        if (!ImageStore::ResolveAssetPath(Path, Asset, &Error))
        {
            DBC_LOG_ERROR("GPU shader path resolution failed: {}", Error);
            return nullptr;
        }
        EffectStage Definition;
        std::vector<Uint8>& Code = Msl ? Definition.Msl : Definition.Bytecode;
        Code = LoadFileBytes(Path);
        if (Code.empty())
        {
            DBC_LOG_ERROR("shader load failed: {}", Path);
            return nullptr;
        }
        Definition.EntryPoint = !EntryPoint.empty() ? std::string(EntryPoint) : (Vertex ? "VSMain" : "PSMain");
        Definition.MslEntryPoint = Definition.EntryPoint;
        Definition.SamplerCount = NumSamplers;
        Definition.UniformBufferCount = NumUniformBuffers;
        SDL_GPUShader* Shader = CreateGpuShader(Definition, Stage);
        if (!Shader)
            DBC_LOG_ERROR("GPU shader creation failed for {}: {}", Asset, SDL_GetError());
        return Shader;
    }

    [[nodiscard]] SDL_GPUShader* GraphicsDeviceSystem::CreateGpuShader(const EffectStage& EffectStageValue,
                                                                       SDL_GPUShaderStage Stage)
    {
        if (!GpuDevice_)
            return nullptr;
        const bool Msl = NativeShaderFormat() == SDL_GPU_SHADERFORMAT_MSL;
        if (Msl && (SDL_GetGPUShaderFormats(GpuDevice_) & SDL_GPU_SHADERFORMAT_MSL) == 0)
        {
            SDL_SetError("GPU device accepts neither SPIR-V nor MSL shaders");
            return nullptr;
        }
        const std::vector<Uint8>& Code = Msl ? EffectStageValue.Msl : EffectStageValue.Bytecode;
        if (Code.empty())
            return nullptr;

        SDL_GPUShaderCreateInfo Info{};
        Info.code_size = Code.size();
        Info.code = Code.data();
        Info.entrypoint = Msl ? EffectStageValue.MslEntryPoint.c_str() : EffectStageValue.EntryPoint.c_str();
        Info.format = Msl ? SDL_GPU_SHADERFORMAT_MSL : SDL_GPU_SHADERFORMAT_SPIRV;
        Info.stage = Stage;
        Info.num_samplers = EffectStageValue.SamplerCount;
        Info.num_uniform_buffers = EffectStageValue.UniformBufferCount;
        return SDL_CreateGPUShader(GpuDevice_, &Info);
    }

    void GraphicsDeviceSystem::ReleaseEffectPipelines(EffectResource& Effect)
    {
        for (auto& [Name, Technique] : Effect.Techniques)
        {
            (void)Name;
            if (!GpuDevice_)
            {
                Technique.Pipelines.fill(nullptr);
                Technique.VertexShader = nullptr;
                Technique.FragmentShader = nullptr;
                continue;
            }
            for (SDL_GPUGraphicsPipeline*& Pipeline : Technique.Pipelines)
            {
                if (Pipeline)
                {
                    SDL_ReleaseGPUGraphicsPipeline(GpuDevice_, Pipeline);
                    Pipeline = nullptr;
                }
            }
            if (Technique.VertexShader)
            {
                SDL_ReleaseGPUShader(GpuDevice_, Technique.VertexShader);
                Technique.VertexShader = nullptr;
            }
            if (Technique.FragmentShader)
            {
                SDL_ReleaseGPUShader(GpuDevice_, Technique.FragmentShader);
                Technique.FragmentShader = nullptr;
            }
        }
    }

    void GraphicsDeviceSystem::ReleaseGpuPipelineResources()
    {
        ReleaseTimingResources();
        ReleaseDynamicBuffers();
        for (auto& [EffectId, Effect] : Effects_)
        {
            (void)EffectId;
            ReleaseEffectPipelines(Effect);
        }
        if (GpuCaptureTexture_)
        {
            SDL_ReleaseGPUTexture(GpuDevice_, GpuCaptureTexture_);
            GpuCaptureTexture_ = nullptr;
        }
        if (GpuFinalColorTexture_)
        {
            SDL_ReleaseGPUTexture(GpuDevice_, GpuFinalColorTexture_);
            GpuFinalColorTexture_ = nullptr;
        }
        GpuCaptureFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
        GpuCaptureWidth_ = 0;
        GpuCaptureHeight_ = 0;
        for (int I = 0; I < 2; ++I)
        {
            if (GpuDepthTexture_[I])
            {
                SDL_ReleaseGPUTexture(GpuDevice_, GpuDepthTexture_[I]);
                GpuDepthTexture_[I] = nullptr;
            }
            if (GpuStorableDepthTexture_[I])
            {
                SDL_ReleaseGPUTexture(GpuDevice_, GpuStorableDepthTexture_[I]);
                GpuStorableDepthTexture_[I] = nullptr;
            }
            GpuDepthWidth_[I] = 0;
            GpuDepthHeight_[I] = 0;
            GpuDepthIsTransient_[I] = false;
            GpuStorableDepthWidth_[I] = 0;
            GpuStorableDepthHeight_[I] = 0;
        }
        GpuColorFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
        GpuDepthFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
        GpuStencilSupported_ = false;
        if (GpuTransferBuffer_)
        {
            SDL_ReleaseGPUTransferBuffer(GpuDevice_, GpuTransferBuffer_);
            GpuTransferBuffer_ = nullptr;
        }
        if (GpuVertexBuffer_)
        {
            SDL_ReleaseGPUBuffer(GpuDevice_, GpuVertexBuffer_);
            GpuVertexBuffer_ = nullptr;
        }
        if (GpuSampler_)
        {
            SDL_ReleaseGPUSampler(GpuDevice_, GpuSampler_);
            GpuSampler_ = nullptr;
        }
        if (GpuSamplerNearest_)
        {
            SDL_ReleaseGPUSampler(GpuDevice_, GpuSamplerNearest_);
            GpuSamplerNearest_ = nullptr;
        }
        for (SDL_GPUSampler*& Sampler : GpuSurfaceSamplers_)
        {
            if (Sampler)
            {
                SDL_ReleaseGPUSampler(GpuDevice_, Sampler);
                Sampler = nullptr;
            }
        }
        if (FinalColorTransferPipeline_ && GpuDevice_)
            SDL_ReleaseGPUGraphicsPipeline(GpuDevice_, FinalColorTransferPipeline_);
        FinalColorTransferPipeline_ = nullptr;
        if (GpuDevice_)
        {
            for (const auto& [Key, Pipeline] : Pipelines_)
            {
                (void)Key;
                if (Pipeline)
                    SDL_ReleaseGPUGraphicsPipeline(GpuDevice_, Pipeline);
            }
            for (SDL_GPUShader*& Shader : EngineShaders_)
            {
                if (Shader)
                {
                    SDL_ReleaseGPUShader(GpuDevice_, Shader);
                    Shader = nullptr;
                }
            }
        }
        Pipelines_.clear();
        EngineShaders_.fill(nullptr);
        GpuPipeline_ = nullptr;
        GpuVertexBufferBytes_ = 0;
        GpuVertexCapacity_ = 0;
    }

    // -----------------------------------------------------------------------
    // Convenience pipeline & mutable accessors
    // -----------------------------------------------------------------------

    SDL_Renderer*& GraphicsDeviceSystem::Renderer()
    {
        return Renderer_;
    }

    SDL_GPUDevice*& GraphicsDeviceSystem::GpuDevice()
    {
        return GpuDevice_;
    }

    SDL_GPUGraphicsPipeline*& GraphicsDeviceSystem::GpuPipeline()
    {
        return GpuPipeline_;
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::GpuPipelineAlphaWrite()
    {
        return SurfacePipeline(false, true, false, false, true, true, false);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::GpuPipelineTransparent()
    {
        return SurfacePipeline(true, false, false, false, true, false, false);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::GpuPipelineAdditive()
    {
        return SurfacePipeline(false, false, true, false, true, false, false);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::GpuPipelineWireframe()
    {
        return SurfacePipeline(false, false, false, true, true, true, false);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::GpuPipelineAlphaWriteWireframe()
    {
        return SurfacePipeline(false, true, false, true, true, true, false);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::GpuPipelineTransparentWireframe()
    {
        return SurfacePipeline(true, false, false, true, true, false, false);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::GpuPipelineAdditiveWireframe()
    {
        return SurfacePipeline(false, false, true, true, true, false, false);
    }

    SDL_GPUSampler*& GraphicsDeviceSystem::GpuSampler()
    {
        return GpuSampler_;
    }

    SDL_GPUSampler*& GraphicsDeviceSystem::GpuSamplerNearest()
    {
        return GpuSamplerNearest_;
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::SurfaceGhostPipeline(int Mode, bool Wireframe, bool DepthWrite,
                                                                        bool DepthTest, bool StencilTest)
    {
        if (Mode < 0 || Mode > 4)
            return nullptr;
        PipelineKey Key{};
        Key.Shader = PipelineShader::TriFull;
        Key.Blend = static_cast<PipelineBlend>(static_cast<int>(PipelineBlend::Ghost0) + Mode);
        Key.Stencil = StencilTest ? PipelineStencilMode::ReflectionTest : PipelineStencilMode::None;
        Key.Wireframe = Wireframe;
        Key.DepthTest = DepthTest;
        Key.DepthWrite = DepthWrite;
        return GetPipeline(Key);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::SurfaceOpaquePipeline(bool Wireframe, bool DepthWrite)
    {
        return SurfacePipeline(false, false, false, Wireframe, true, DepthWrite, false);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::SurfacePipeline(bool Transparent, bool AlphaDepthWrite,
                                                                   bool Additive, bool Wireframe, bool DepthTest,
                                                                   bool DepthWrite, bool StencilTest)
    {
        PipelineKey Key{};
        Key.Shader = PipelineShader::TriFull;
        Key.Blend = Additive ? PipelineBlend::Additive
                             : ((Transparent || AlphaDepthWrite) ? PipelineBlend::Alpha : PipelineBlend::Opaque);
        Key.Stencil = StencilTest ? PipelineStencilMode::ReflectionTest : PipelineStencilMode::None;
        Key.Wireframe = Wireframe;
        Key.DepthTest = DepthTest;
        Key.DepthWrite = DepthWrite;
        return GetPipeline(Key);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::TerrainPipeline(bool Wireframe, bool Simple, bool OpaqueNoDiscard)
    {
        PipelineKey Key{};
        Key.Shader = Simple ? PipelineShader::TerrainSimpleOpaque
                            : (OpaqueNoDiscard ? PipelineShader::TerrainOpaque : PipelineShader::TerrainFull);
        Key.Blend = PipelineBlend::Opaque;
        Key.CullBack = true;
        Key.Wireframe = Wireframe;
        return GetPipeline(Key);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::TerrainDepthPipeline()
    {
        PipelineKey Key{};
        Key.Shader = PipelineShader::TerrainDepth;
        Key.Blend = PipelineBlend::ColorWriteOff;
        Key.CullBack = true;
        return GetPipeline(Key);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::MeshPipeline(bool Cull, bool Wireframe, bool Simple,
                                                                bool OpaqueNoDiscard)
    {
        PipelineKey Key{};
        if (Simple)
            Key.Shader = OpaqueNoDiscard ? PipelineShader::MeshSimpleOpaque : PipelineShader::MeshSimple;
        else
            Key.Shader = OpaqueNoDiscard ? PipelineShader::MeshOpaque : PipelineShader::MeshFull;
        Key.Blend = PipelineBlend::Opaque;
        Key.CullBack = Cull;
        Key.ClockwiseFront = true;
        Key.Wireframe = Wireframe;
        return GetPipeline(Key);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::ReflectionMaskPipeline()
    {
        PipelineKey Key{};
        Key.Shader = PipelineShader::TriFull;
        Key.Blend = PipelineBlend::ColorWriteOff;
        Key.Stencil = PipelineStencilMode::ReflectionWrite;
        Key.DepthWrite = false;
        return GetPipeline(Key);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::ShadowDepthPipeline()
    {
        PipelineKey Key{};
        Key.Shader = PipelineShader::ShadowDepth;
        Key.Blend = PipelineBlend::ColorWriteOff;
        return GetPipeline(Key);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::ShadowNearCapPipeline()
    {
        PipelineKey Key{};
        Key.Shader = PipelineShader::ShadowNearCap;
        Key.Blend = PipelineBlend::ColorWriteOff;
        Key.Stencil = PipelineStencilMode::ShadowVolumeCount;
        Key.DepthWrite = false;
        Key.DepthClip = false;
        return GetPipeline(Key);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::ShadowVolumePipeline()
    {
        PipelineKey Key{};
        Key.Shader = PipelineShader::ShadowVolume;
        Key.Blend = PipelineBlend::ColorWriteOff;
        Key.Stencil = PipelineStencilMode::ShadowVolumeCount;
        Key.DepthWrite = false;
        Key.DepthClip = false;
        return GetPipeline(Key);
    }

    SDL_GPUGraphicsPipeline* GraphicsDeviceSystem::ShadowOverlayPipeline()
    {
        PipelineKey Key{};
        Key.Shader = PipelineShader::TriSimple;
        Key.Blend = PipelineBlend::Alpha;
        Key.Stencil = PipelineStencilMode::ShadowOverlayTest;
        Key.DepthTest = false;
        Key.DepthWrite = false;
        return GetPipeline(Key);
    }

    SDL_GPUSampler* GraphicsDeviceSystem::SurfaceSampler(int AddressMode, bool Filter, int MipMode) const
    {
        const int Address = std::clamp(AddressMode, 0, 2);
        const int FilterIndex = Filter ? 1 : 0;
        const int Mip = MipMode < 0 ? 0 : (MipMode == 1 ? 1 : 2);
        return GpuSurfaceSamplers_[static_cast<size_t>(Address * 6 + FilterIndex * 3 + Mip)];
    }

    SDL_GPUBuffer*& GraphicsDeviceSystem::GpuVertexBuffer()
    {
        return GpuVertexBuffer_;
    }

    SDL_GPUTransferBuffer*& GraphicsDeviceSystem::GpuTransferBuffer()
    {
        return GpuTransferBuffer_;
    }

    SDL_GPUTexture*& GraphicsDeviceSystem::GpuDepthTexture(int Index)
    {
        return GpuDepthTexture_[Index];
    }

    SDL_GPUTextureFormat& GraphicsDeviceSystem::GpuDepthFormat()
    {
        return GpuDepthFormat_;
    }

    Uint32& GraphicsDeviceSystem::GpuDepthWidth(int Index)
    {
        return GpuDepthWidth_[Index];
    }

    Uint32& GraphicsDeviceSystem::GpuDepthHeight(int Index)
    {
        return GpuDepthHeight_[Index];
    }

    Uint32& GraphicsDeviceSystem::GpuVertexCapacity()
    {
        return GpuVertexCapacity_;
    }

    SDL_Texture*& GraphicsDeviceSystem::WhiteTexture()
    {
        return WhiteTexture_;
    }

    SDL_GPUTexture*& GraphicsDeviceSystem::WhiteGpuTexture()
    {
        return WhiteGpuTexture_;
    }

    SDL_GPUTexture*& GraphicsDeviceSystem::WhiteCubeGpuTexture()
    {
        return WhiteCubeGpuTexture_;
    }

} // namespace dbc
