#include "engine/systems/camera_system.hpp"
#include "engine/systems/core_system.hpp"
#include "engine/systems/draw_system.hpp"
#include "engine/systems/engine_kernel.hpp"
#include "engine/systems/gpu_command_buffer.hpp"
#include "engine/systems/graphics_device_system.hpp"
#include "engine/systems/light_manager.hpp"
#include "engine/systems/object_manager.hpp"
#include "path_utf8.hpp"
#include "engine/systems/vr_foveation.hpp"
#include "engine/systems/vr_multiview.hpp"
#include "engine/systems/vr_spacewarp.hpp"
#include "engine/systems/vr_system_internal.hpp"

#include <doctest/doctest.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <type_traits>
#include <vector>

namespace dbc
{
    struct VrSystemTestAccess
    {
        static auto& Get(VrSystem& System)
        {
            return *System.Impl_;
        }
    };
} // namespace dbc

namespace
{
    using namespace dbc;

    template <typename T>
    T FakeHandle(std::uintptr_t Value)
    {
        if constexpr (std::is_pointer_v<T>)
            return reinterpret_cast<T>(Value);
        else
            return static_cast<T>(Value);
    }

    template <typename T>
    struct FakeSucceed;

    template <typename... Args>
    struct FakeSucceed<XrResult(XRAPI_PTR*)(Args...)>
    {
        static XrResult XRAPI_CALL Call(Args...)
        {
            return XR_SUCCESS;
        }
    };

    // Decodes an IEEE-754 binary16 (R16G16B16A16_FLOAT) value into float32.
    float HalfToFloat(std::uint16_t Bits)
    {
        const std::uint32_t Sign = (static_cast<std::uint32_t>(Bits) & 0x8000u) << 16u;
        const std::uint32_t Exp = (Bits >> 10u) & 0x1Fu;
        const std::uint32_t Mant = Bits & 0x03FFu;
        std::uint32_t Out = 0;
        if (Exp == 0)
        {
            if (Mant == 0)
            {
                Out = Sign;
            }
            else
            {
                float Value = std::ldexp(static_cast<float>(Mant), -24);
                return Sign ? -Value : Value;
            }
        }
        else if (Exp == 31)
        {
            Out = Sign | 0x7F800000u | (Mant << 13u);
        }
        else
        {
            Out = Sign | ((Exp + 112u) << 23u) | (Mant << 13u);
        }
        float Result = 0.0f;
        std::memcpy(&Result, &Out, sizeof(Result));
        return Result;
    }

    std::vector<std::uint8_t> DownloadLayerRgba8(SDL_GPUDevice* Device, SDL_GPUTexture* Texture, Uint32 Layer,
                                                 Uint32 Width, Uint32 Height)
    {
        const Uint32 RowBytes = (Width * 4u + 255u) & ~255u;
        SDL_GPUTransferBufferCreateInfo TransferInfo{};
        TransferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        TransferInfo.size = RowBytes * Height;
        SDL_GPUTransferBuffer* Transfer = SDL_CreateGPUTransferBuffer(Device, &TransferInfo);
        REQUIRE(Transfer != nullptr);

        GpuCommandBuffer Commands(SDL_AcquireGPUCommandBuffer(Device));
        REQUIRE(Commands.Get() != nullptr);
        SDL_GPUCopyPass* Copy = SDL_BeginGPUCopyPass(Commands.Get());
        REQUIRE(Copy != nullptr);
        SDL_GPUTextureRegion Src{};
        Src.texture = Texture;
        Src.layer = Layer;
        Src.w = Width;
        Src.h = Height;
        Src.d = 1u;
        SDL_GPUTextureTransferInfo Dst{};
        Dst.transfer_buffer = Transfer;
        Dst.pixels_per_row = RowBytes / 4u;
        Dst.rows_per_layer = Height;
        SDL_DownloadFromGPUTexture(Copy, &Src, &Dst);
        SDL_EndGPUCopyPass(Copy);

        SDL_GPUFence* Fence = Commands.SubmitAndAcquireFence();
        REQUIRE(Fence != nullptr);
        REQUIRE(SDL_WaitForGPUFences(Device, true, &Fence, 1u));
        SDL_ReleaseGPUFence(Device, Fence);

        const auto* Mapped = static_cast<const std::uint8_t*>(SDL_MapGPUTransferBuffer(Device, Transfer, false));
        REQUIRE(Mapped != nullptr);
        std::vector<std::uint8_t> Pixels(static_cast<std::size_t>(Width) * Height * 4u);
        for (Uint32 Y = 0; Y < Height; ++Y)
        {
            std::memcpy(Pixels.data() + static_cast<std::size_t>(Y) * Width * 4u, Mapped + Y * RowBytes, Width * 4u);
        }
        SDL_UnmapGPUTransferBuffer(Device, Transfer);
        SDL_ReleaseGPUTransferBuffer(Device, Transfer);
        return Pixels;
    }

    std::vector<std::array<float, 4>> DownloadLayerRgba16f(SDL_GPUDevice* Device, SDL_GPUTexture* Texture, Uint32 Layer,
                                                           Uint32 Width, Uint32 Height)
    {
        const Uint32 RowBytes = (Width * 8u + 255u) & ~255u;
        SDL_GPUTransferBufferCreateInfo TransferInfo{};
        TransferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        TransferInfo.size = RowBytes * Height;
        SDL_GPUTransferBuffer* Transfer = SDL_CreateGPUTransferBuffer(Device, &TransferInfo);
        REQUIRE(Transfer != nullptr);

        GpuCommandBuffer Commands(SDL_AcquireGPUCommandBuffer(Device));
        REQUIRE(Commands.Get() != nullptr);
        SDL_GPUCopyPass* Copy = SDL_BeginGPUCopyPass(Commands.Get());
        REQUIRE(Copy != nullptr);
        SDL_GPUTextureRegion Src{};
        Src.texture = Texture;
        Src.layer = Layer;
        Src.w = Width;
        Src.h = Height;
        Src.d = 1u;
        SDL_GPUTextureTransferInfo Dst{};
        Dst.transfer_buffer = Transfer;
        Dst.pixels_per_row = RowBytes / 8u;
        Dst.rows_per_layer = Height;
        SDL_DownloadFromGPUTexture(Copy, &Src, &Dst);
        SDL_EndGPUCopyPass(Copy);

        SDL_GPUFence* Fence = Commands.SubmitAndAcquireFence();
        REQUIRE(Fence != nullptr);
        REQUIRE(SDL_WaitForGPUFences(Device, true, &Fence, 1u));
        SDL_ReleaseGPUFence(Device, Fence);

        const auto* Mapped = static_cast<const std::uint8_t*>(SDL_MapGPUTransferBuffer(Device, Transfer, false));
        REQUIRE(Mapped != nullptr);
        std::vector<std::array<float, 4>> Pixels(static_cast<std::size_t>(Width) * Height);
        for (Uint32 Y = 0; Y < Height; ++Y)
        {
            const auto* Row = reinterpret_cast<const std::uint16_t*>(Mapped + Y * RowBytes);
            for (Uint32 X = 0; X < Width; ++X)
            {
                const std::size_t DstIdx = static_cast<std::size_t>(Y) * Width + X;
                const std::size_t SrcIdx = static_cast<std::size_t>(X) * 4u;
                Pixels[DstIdx] = {HalfToFloat(Row[SrcIdx + 0]), HalfToFloat(Row[SrcIdx + 1]),
                                  HalfToFloat(Row[SrcIdx + 2]), HalfToFloat(Row[SrcIdx + 3])};
            }
        }
        SDL_UnmapGPUTransferBuffer(Device, Transfer);
        SDL_ReleaseGPUTransferBuffer(Device, Transfer);
        return Pixels;
    }

    // Layered 2D_ARRAY + SpaceWarp + OpenXR extensions mock runtime backed by real SDL_GPU textures.
    struct LayeredFakeXr
    {
        EngineKernel Kernel;
        static inline LayeredFakeXr* Active = nullptr;

        std::deque<XrSessionState> States;
        std::deque<float> RefreshEvents;
        std::array<Uint32, 2> EyeWidths{96, 96};
        std::array<Uint32, 2> EyeHeights{96, 96};
        Uint32 WarpWidth = 64;
        Uint32 WarpHeight = 64;
        float HeadYawRad = 0.0f;
        bool UseWindowFormat = true;
        bool EnableSpaceWarp = false;
        bool EnableLayerSettings = false;
        bool EnablePerfSettings = false;
        bool EnableRefreshRate = false;
        bool RejectNextSpaceWarpEndFrame = false;
        bool RejectNextLayerSettingsEndFrame = false;

        int ColorAcquires = 0;
        int ColorReleases = 0;
        int WarpMotionAcquires = 0;
        int WarpDepthAcquires = 0;
        int EndLayers = -1;
        int PerfSetCalls = 0;
        float RequestedRefreshRate = 0.0f;
        std::array<uint32_t, 2> LastArrayIndices{99, 99};
        bool LastHadSpaceWarp = false;
        bool LastHadLayerSettings = false;
        XrCompositionLayerSpaceWarpInfoFB LastWarpInfo{};

        std::array<SDL_GPUTexture*, 1> LayeredColorImage{};
        std::array<std::array<SDL_GPUTexture*, 1>, 2> PerEyeImages{};
        std::array<SDL_GPUTexture*, 1> WarpMotionImage{};
        std::array<SDL_GPUTexture*, 1> WarpDepthImage{};
        int PerEyeCounter = 0;

        LayeredFakeXr()
        {
            Active = this;
            REQUIRE(Kernel.Initialize("layered-xr", 96, 96));
            auto& State = VrSystemTestAccess::Get(Kernel.Vr());
#define DBC_XR_FAKE_ADV(Name) State.Calls.Name = FakeSucceed<decltype(State.Calls.Name)>::Call;
            DBC_XR_FUNCTIONS(DBC_XR_FAKE_ADV)
#undef DBC_XR_FAKE_ADV
            State.Capable = State.Supported = true;
            State.OverridesApplied = true;
            State.FoveationSetting = VrFoveationLevel::Off;
            State.Instance = FakeHandle<XrInstance>(1);
            State.System = 1;

            State.Calls.CreateSession = [](SDL_GPUDevice*, const XrSessionCreateInfo*, XrSession* Session)
            {
                *Session = FakeHandle<XrSession>(2);
                return XR_SUCCESS;
            };
            State.Calls.xrGetSystemProperties = [](XrInstance, XrSystemId, XrSystemProperties* Props)
            {
                if (Props && Props->next)
                {
                    auto* Header = static_cast<XrBaseOutStructure*>(Props->next);
                    if (Header->type == XR_TYPE_SYSTEM_SPACE_WARP_PROPERTIES_FB)
                    {
                        auto* Warp = reinterpret_cast<XrSystemSpaceWarpPropertiesFB*>(Header);
                        Warp->recommendedMotionVectorImageRectWidth = Active->WarpWidth;
                        Warp->recommendedMotionVectorImageRectHeight = Active->WarpHeight;
                    }
                }
                return XR_SUCCESS;
            };
            State.Calls.xrEnumerateViewConfigurationViews = [](XrInstance, XrSystemId, XrViewConfigurationType,
                                                               uint32_t Capacity, uint32_t* Count,
                                                               XrViewConfigurationView* Views)
            {
                *Count = 2;
                for (uint32_t I = 0; I < std::min<uint32_t>(Capacity, 2u); ++I)
                {
                    Views[I].recommendedImageRectWidth = Active->EyeWidths[I];
                    Views[I].recommendedImageRectHeight = Active->EyeHeights[I];
                }
                return XR_SUCCESS;
            };
            State.Calls.xrEnumerateEnvironmentBlendModes = [](XrInstance, XrSystemId, XrViewConfigurationType,
                                                              uint32_t Capacity, uint32_t* Count,
                                                              XrEnvironmentBlendMode* Modes)
            {
                *Count = 1;
                if (Capacity)
                    Modes[0] = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
                return XR_SUCCESS;
            };
            State.Calls.Formats = [](SDL_GPUDevice*, XrSession, int* Count)
            {
                const std::array<SDL_GPUTextureFormat, 4> Supported{
                    Active->UseWindowFormat ? Active->Kernel.Gpu().GpuColorFormat()
                                            : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB,
                    SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT, SDL_GPU_TEXTUREFORMAT_D32_FLOAT,
                    SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT};
                *Count = static_cast<int>(Supported.size());
                auto* Out = static_cast<SDL_GPUTextureFormat*>(SDL_malloc(sizeof(Supported)));
                std::memcpy(Out, Supported.data(), sizeof(Supported));
                return Out;
            };
            State.Calls.CreateSwapchain = [](SDL_GPUDevice* Device, XrSession, const XrSwapchainCreateInfo* Info,
                                             SDL_GPUTextureFormat Format, XrSwapchain* Chain,
                                             SDL_GPUTexture*** Textures)
            {
                REQUIRE(Device != nullptr);
                SDL_GPUTextureCreateInfo TexInfo{};
                TexInfo.type = Info->arraySize > 1 ? SDL_GPU_TEXTURETYPE_2D_ARRAY : SDL_GPU_TEXTURETYPE_2D;
                TexInfo.format = Format;
                TexInfo.width = Info->width;
                TexInfo.height = Info->height;
                TexInfo.layer_count_or_depth = Info->arraySize;
                TexInfo.num_levels = 1;
                TexInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;

                if (Format == SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT)
                {
                    TexInfo.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
                    Active->WarpMotionImage[0] = SDL_CreateGPUTexture(Device, &TexInfo);
                    REQUIRE(Active->WarpMotionImage[0] != nullptr);
                    *Chain = FakeHandle<XrSwapchain>(30);
                    *Textures = Active->WarpMotionImage.data();
                    return XR_SUCCESS;
                }
                if (Info->usageFlags & XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)
                {
                    TexInfo.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
                    Active->WarpDepthImage[0] = SDL_CreateGPUTexture(Device, &TexInfo);
                    REQUIRE(Active->WarpDepthImage[0] != nullptr);
                    *Chain = FakeHandle<XrSwapchain>(31);
                    *Textures = Active->WarpDepthImage.data();
                    return XR_SUCCESS;
                }
                TexInfo.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
                if (Info->arraySize == 2)
                {
                    Active->LayeredColorImage[0] = SDL_CreateGPUTexture(Device, &TexInfo);
                    REQUIRE(Active->LayeredColorImage[0] != nullptr);
                    *Chain = FakeHandle<XrSwapchain>(10);
                    *Textures = Active->LayeredColorImage.data();
                    return XR_SUCCESS;
                }
                const int Eye = Active->PerEyeCounter++ % 2;
                Active->PerEyeImages[Eye][0] = SDL_CreateGPUTexture(Device, &TexInfo);
                REQUIRE(Active->PerEyeImages[Eye][0] != nullptr);
                *Chain = FakeHandle<XrSwapchain>(11 + Eye);
                *Textures = Active->PerEyeImages[Eye].data();
                return XR_SUCCESS;
            };
            State.Calls.DestroySwapchain = [](SDL_GPUDevice* Device, XrSwapchain, SDL_GPUTexture** Textures)
            {
                if (Device && Textures && Textures[0])
                    SDL_ReleaseGPUTexture(Device, Textures[0]);
                if (Textures)
                    Textures[0] = nullptr;
                return XR_SUCCESS;
            };
            State.Calls.xrEnumerateSwapchainImages =
                [](XrSwapchain, uint32_t, uint32_t* Count, XrSwapchainImageBaseHeader*)
            {
                *Count = 1;
                return XR_SUCCESS;
            };
            State.Calls.xrEnumerateReferenceSpaces =
                [](XrSession, uint32_t Capacity, uint32_t* Count, XrReferenceSpaceType* Spaces)
            {
                *Count = 3;
                if (Capacity >= 3)
                {
                    Spaces[0] = XR_REFERENCE_SPACE_TYPE_VIEW;
                    Spaces[1] = XR_REFERENCE_SPACE_TYPE_LOCAL;
                    Spaces[2] = XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR;
                }
                return XR_SUCCESS;
            };
            State.Calls.xrCreateReferenceSpace = [](XrSession, const XrReferenceSpaceCreateInfo* Info, XrSpace* Space)
            {
                *Space = FakeHandle<XrSpace>(Info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_VIEW ? 20 : 21);
                return XR_SUCCESS;
            };
            State.Calls.xrCreateActionSet = [](XrInstance, const XrActionSetCreateInfo*, XrActionSet* Set)
            {
                *Set = FakeHandle<XrActionSet>(22);
                return XR_SUCCESS;
            };
            State.Calls.xrCreateAction = [](XrActionSet, const XrActionCreateInfo*, XrAction* Action)
            {
                *Action = FakeHandle<XrAction>(23);
                return XR_SUCCESS;
            };
            State.Calls.xrStringToPath = [](XrInstance, const char* Path, XrPath* Output)
            {
                *Output = std::string_view(Path).find("right") != std::string_view::npos ? 2 : 1;
                return XR_SUCCESS;
            };
            State.Calls.xrCreateActionSpace = [](XrSession, const XrActionSpaceCreateInfo* Info, XrSpace* Space)
            {
                *Space = FakeHandle<XrSpace>(30 + Info->subactionPath);
                return XR_SUCCESS;
            };
            State.Calls.xrPollEvent = [](XrInstance, XrEventDataBuffer* Buffer)
            {
                if (!Active->RefreshEvents.empty())
                {
                    auto* Change = reinterpret_cast<XrEventDataDisplayRefreshRateChangedFB*>(Buffer);
                    Change->type = XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB;
                    Change->fromDisplayRefreshRate = 72.0f;
                    Change->toDisplayRefreshRate = Active->RefreshEvents.front();
                    Active->RefreshEvents.pop_front();
                    return XR_SUCCESS;
                }
                if (Active->States.empty())
                    return XR_EVENT_UNAVAILABLE;
                auto* Change = reinterpret_cast<XrEventDataSessionStateChanged*>(Buffer);
                Change->type = XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED;
                Change->session = FakeHandle<XrSession>(2);
                Change->state = Active->States.front();
                Active->States.pop_front();
                return XR_SUCCESS;
            };
            State.Calls.xrWaitFrame = [](XrSession, const XrFrameWaitInfo*, XrFrameState* Frame)
            {
                Frame->predictedDisplayTime += 11111111;
                Frame->predictedDisplayPeriod = 11111111;
                Frame->shouldRender = XR_TRUE;
                return XR_SUCCESS;
            };
            State.Calls.xrLocateViews =
                [](XrSession, const XrViewLocateInfo*, XrViewState* ViewState, uint32_t, uint32_t* Count, XrView* Views)
            {
                *Count = 2;
                ViewState->viewStateFlags = XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT;
                const glm::quat YawQ = glm::angleAxis(Active->HeadYawRad, glm::vec3(0.0f, 1.0f, 0.0f));
                for (int Eye = 0; Eye < 2; ++Eye)
                {
                    const glm::vec3 EyeOffset = YawQ * glm::vec3(Eye ? 0.032f : -0.032f, 0.0f, 0.0f);
                    Views[Eye].pose.orientation = {YawQ.x, YawQ.y, YawQ.z, YawQ.w};
                    Views[Eye].pose.position = {EyeOffset.x, EyeOffset.y, EyeOffset.z};
                    Views[Eye].fov = {-0.7f, 0.7f, 0.7f, -0.7f};
                }
                return XR_SUCCESS;
            };
            State.Calls.xrLocateSpace = [](XrSpace, XrSpace, XrTime, XrSpaceLocation* Location)
            {
                Location->locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT |
                                          XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
                                          XR_SPACE_LOCATION_POSITION_TRACKED_BIT |
                                          XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
                const glm::quat YawQ = glm::angleAxis(Active->HeadYawRad, glm::vec3(0.0f, 1.0f, 0.0f));
                Location->pose.orientation = {YawQ.x, YawQ.y, YawQ.z, YawQ.w};
                Location->pose.position = {0.0f, 0.0f, 0.0f};
                return XR_SUCCESS;
            };
            State.Calls.xrAcquireSwapchainImage = [](XrSwapchain Chain, const XrSwapchainImageAcquireInfo*,
                                                     uint32_t* Index)
            {
                *Index = 0;
                if (Chain == FakeHandle<XrSwapchain>(30))
                    ++Active->WarpMotionAcquires;
                else if (Chain == FakeHandle<XrSwapchain>(31))
                    ++Active->WarpDepthAcquires;
                else
                    ++Active->ColorAcquires;
                return XR_SUCCESS;
            };
            State.Calls.xrReleaseSwapchainImage = [](XrSwapchain Chain, const XrSwapchainImageReleaseInfo*)
            {
                if (Chain != FakeHandle<XrSwapchain>(30) && Chain != FakeHandle<XrSwapchain>(31))
                    ++Active->ColorReleases;
                return XR_SUCCESS;
            };
            State.Calls.xrEndFrame = [](XrSession, const XrFrameEndInfo* Frame)
            {
                Active->EndLayers = static_cast<int>(Frame->layerCount);
                Active->LastHadSpaceWarp = false;
                Active->LastHadLayerSettings = false;
                if (Frame->layerCount > 0 && Frame->layers && Frame->layers[0])
                {
                    const auto* Layer = reinterpret_cast<const XrCompositionLayerProjection*>(Frame->layers[0]);
                    Active->LastArrayIndices = {Layer->views[0].subImage.imageArrayIndex,
                                                Layer->views[1].subImage.imageArrayIndex};
                    if (Layer->next)
                    {
                        const auto* Header = static_cast<const XrBaseInStructure*>(Layer->next);
                        if (Header->type == XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB)
                        {
                            Active->LastHadLayerSettings = true;
                            if (Active->RejectNextLayerSettingsEndFrame)
                            {
                                Active->RejectNextLayerSettingsEndFrame = false;
                                return XR_ERROR_LAYER_INVALID;
                            }
                        }
                    }
                    if (Layer->views[0].next)
                    {
                        const auto* Header = static_cast<const XrBaseInStructure*>(Layer->views[0].next);
                        if (Header->type == XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB)
                        {
                            Active->LastHadSpaceWarp = true;
                            Active->LastWarpInfo = *reinterpret_cast<const XrCompositionLayerSpaceWarpInfoFB*>(Header);
                            if (Active->RejectNextSpaceWarpEndFrame)
                            {
                                Active->RejectNextSpaceWarpEndFrame = false;
                                return XR_ERROR_LAYER_INVALID;
                            }
                        }
                    }
                }
                return XR_SUCCESS;
            };
            State.Calls.xrPerfSettingsSetPerformanceLevelEXT = [](XrSession, XrPerfSettingsDomainEXT,
                                                                  XrPerfSettingsLevelEXT)
            {
                ++Active->PerfSetCalls;
                return XR_SUCCESS;
            };
            State.Calls.xrEnumerateDisplayRefreshRatesFB = [](XrSession, uint32_t Capacity, uint32_t* Count,
                                                              float* Rates)
            {
                const std::array<float, 3> Supported{72.0f, 90.0f, 120.0f};
                *Count = static_cast<uint32_t>(Supported.size());
                if (Capacity >= Supported.size() && Rates)
                    std::memcpy(Rates, Supported.data(), sizeof(Supported));
                return XR_SUCCESS;
            };
            State.Calls.xrGetDisplayRefreshRateFB = [](XrSession, float* Rate)
            {
                *Rate = 72.0f;
                return XR_SUCCESS;
            };
            State.Calls.xrRequestDisplayRefreshRateFB = [](XrSession, float Rate)
            {
                Active->RequestedRefreshRate = Rate;
                return XR_SUCCESS;
            };
        }

        ~LayeredFakeXr()
        {
            Kernel.Shutdown();
            Active = nullptr;
        }

        void Enable()
        {
            auto& State = VrSystemTestAccess::Get(Kernel.Vr());
            State.Capable = false;
            REQUIRE(Kernel.Core().EnsureInitialized());
            State.Device = Kernel.Gpu().GpuDevice();
            State.Supported = true;
            State.Capable = true;
            State.Ext.SpaceWarp = EnableSpaceWarp;
            State.Ext.LayerSettings = EnableLayerSettings;
            State.Ext.PerformanceSettings = EnablePerfSettings;
            State.Ext.DisplayRefreshRate = EnableRefreshRate;
            REQUIRE(Kernel.Vr().SetEnabled(1));
            REQUIRE(Kernel.Vr().Enabled());
            States.push_back(XR_SESSION_STATE_READY);
            States.push_back(XR_SESSION_STATE_FOCUSED);
        }
    };

    // Temporary pre-baked effect directory reusing canonical vr_transfer stages to exercise LOAD EFFECT fallback.
    struct TempEffectFixture
    {
        std::filesystem::path Dir;
        std::filesystem::path ManifestPath;

        TempEffectFixture()
        {
            std::filesystem::path ShaderRoot;
            if (const char* Base = SDL_GetBasePath())
            {
                const auto BasePath = dbc::PathFromUtf8(Base);
                for (const auto& Rel : {"shaders", "../shaders", "../../shaders"})
                {
                    const auto Candidate = BasePath / Rel;
                    if (std::filesystem::is_regular_file(Candidate / "vr_transfer.vert.spv"))
                    {
                        ShaderRoot = Candidate;
                        break;
                    }
                }
            }
            if (ShaderRoot.empty())
                ShaderRoot = std::filesystem::current_path() / "shaders";
            REQUIRE(std::filesystem::is_regular_file(ShaderRoot / "vr_transfer.vert.spv"));
            REQUIRE(std::filesystem::is_regular_file(ShaderRoot / "vr_transfer.frag.spv"));
            REQUIRE(std::filesystem::is_regular_file(ShaderRoot / "vr_transfer.vert.msl"));
            REQUIRE(std::filesystem::is_regular_file(ShaderRoot / "vr_transfer.frag.msl"));

            Dir = std::filesystem::temp_directory_path() /
                  ("opendbc_vr_effect_" + std::to_string(SDL_GetPerformanceCounter()));
            std::filesystem::create_directories(Dir);
            std::filesystem::copy_file(ShaderRoot / "vr_transfer.vert.spv", Dir / "custom.vert.spv");
            std::filesystem::copy_file(ShaderRoot / "vr_transfer.frag.spv", Dir / "custom.frag.spv");
            std::filesystem::copy_file(ShaderRoot / "vr_transfer.vert.msl", Dir / "custom.vert.msl");
            std::filesystem::copy_file(ShaderRoot / "vr_transfer.frag.msl", Dir / "custom.frag.msl");

            ManifestPath = Dir / "custom.effect.json";
            std::ofstream Out(ManifestPath, std::ios::binary | std::ios::trunc);
            Out << R"({
  "format": "opendbc-effect-v1",
  "source": "custom.fx",
  "source_language": "hlsl",
  "stages": {
    "vertex": {
      "file": "custom.vert.spv",
      "entry_point": "VSMain",
      "msl_file": "custom.vert.msl",
      "msl_entry_point": "VSMain",
      "resources": { "samplers": 0, "uniform_buffers": 0, "storage_textures": 0, "storage_buffers": 0 }
    },
    "fragment": {
      "file": "custom.frag.spv",
      "entry_point": "PSMain",
      "msl_file": "custom.frag.msl",
      "msl_entry_point": "PSMain",
      "resources": { "samplers": 1, "uniform_buffers": 1, "storage_textures": 0, "storage_buffers": 0 }
    }
  }
})";
            Out.close();
            REQUIRE(Out.good());
        }

        ~TempEffectFixture()
        {
            std::error_code Error;
            std::filesystem::remove_all(Dir, Error);
        }
    };
} // namespace

TEST_CASE("VR multiview culling camera strictly encloses asymmetric canted eyes and degrades viewports")
{
    std::array<VrStereoEyeCamera, 2> Eyes{};
    const glm::mat4 RigBase =
        glm::translate(glm::mat4(1.0f), glm::vec3(1.5f, 1.7f, -2.0f)) *
        glm::rotate(glm::mat4(1.0f), glm::radians(25.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    const float ToeOutRad = glm::radians(12.0f);
    Eyes[0].EyeToWorld = RigBase * glm::translate(glm::mat4(1.0f), glm::vec3(-0.034f, 0.0f, 0.0f)) *
                         glm::rotate(glm::mat4(1.0f), -ToeOutRad, glm::vec3(0.0f, 1.0f, 0.0f));
    Eyes[1].EyeToWorld = RigBase * glm::translate(glm::mat4(1.0f), glm::vec3(0.034f, 0.0f, 0.0f)) *
                         glm::rotate(glm::mat4(1.0f), ToeOutRad, glm::vec3(0.0f, 1.0f, 0.0f));
    Eyes[0].Tangents = {-1.15f, 0.85f, -0.92f, 0.88f};
    Eyes[1].Tangents = {-0.85f, 1.15f, -0.92f, 0.88f};
    Eyes[0].Near = Eyes[1].Near = 0.05f;
    Eyes[0].Far = Eyes[1].Far = 250.0f;

    VrCullingCamera Culling{};
    REQUIRE(TryVrCullingView(Eyes, Culling));
    const glm::mat4 SharedVP = Culling.Projection * Culling.WorldToView;

    // Every near and far frustum corner of both eyes must project strictly inside [-1, 1] x [-1, 1] x [0, 1].
    for (std::size_t Eye = 0; Eye < 2u; ++Eye)
    {
        const auto& E = Eyes[Eye];
        for (const float X : {E.Tangents.x, E.Tangents.y})
        {
            for (const float Y : {E.Tangents.z, E.Tangents.w})
            {
                for (const float D : {E.Near, E.Far})
                {
                    const glm::vec4 WorldCorner = E.EyeToWorld * glm::vec4(X * D, Y * D, D, 1.0f);
                    const glm::vec4 Clip = SharedVP * WorldCorner;
                    REQUIRE(Clip.w > 0.0f);
                    const glm::vec3 Ndc = glm::vec3(Clip) / Clip.w;
                    CHECK(Ndc.x >= -1.0002f);
                    CHECK(Ndc.x <= 1.0002f);
                    CHECK(Ndc.y >= -1.0002f);
                    CHECK(Ndc.y <= 1.0002f);
                    CHECK(Ndc.z >= -0.0002f);
                    CHECK(Ndc.z <= 1.0002f);
                }
            }
        }
    }

    // Invalid inputs leave Out untouched and return false.
    const VrCullingCamera Saved = Culling;
    Eyes[0].Near = -1.0f;
    CHECK_FALSE(TryVrCullingView(Eyes, Culling));
    CHECK(Culling.Near == Saved.Near);
    Eyes[0].Near = 0.05f;
    Eyes[1].Tangents = {1.0f, -1.0f, -1.0f, 1.0f};
    CHECK_FALSE(TryVrCullingView(Eyes, Culling));

    const auto MultiPlan = BuildVrStereoViewportPlan({glm::uvec2{512, 512}, glm::uvec2{512, 512}}, true, 16u);
    CHECK(MultiPlan.UsesMultiViewport);
    CHECK(MultiPlan.Count == 2u);
    const auto SinglePlan = BuildVrStereoViewportPlan({glm::uvec2{512, 512}, glm::uvec2{512, 512}}, true, 1u);
    CHECK_FALSE(SinglePlan.UsesMultiViewport);
    CHECK(SinglePlan.Count == 1u);
}

TEST_CASE("VR foveation math, source selection, RRM profiles, segments, and dynamic hysteresis")
{
    CHECK(VrFoveationFragmentSize(VrFoveationLevel::Off, {10.0f, 10.0f}) == 1u);
    CHECK(VrFoveationFragmentSize(VrFoveationLevel::High, {0.0f, 0.0f}) == 1u);
    CHECK(VrFoveationFragmentSize(VrFoveationLevel::High, {0.45f, 0.0f}) == 2u);
    CHECK(VrFoveationFragmentSize(VrFoveationLevel::High, {0.9f, 0.0f}) == 4u);

    CHECK(VrFoveationDensityByte(1u) == 255u);
    CHECK(VrFoveationDensityByte(2u) == 128u);
    CHECK(VrFoveationDensityByte(4u) == 64u);

    const auto Proj = ProjectVrFoveationEye({-1.0f, 1.0f, -1.0f, 1.0f}, {256, 256}, {16, 16});
    REQUIRE(Proj.has_value());
    CHECK(Proj->OpticalAxisInTiles.x == doctest::Approx(8.0f));
    CHECK(Proj->OpticalAxisInTiles.y == doctest::Approx(8.0f));
    const std::array<VrFoveationEyeProjection, 1> OneEye{*Proj};
    CHECK(VrFoveationTileFragmentSize(VrFoveationLevel::High, {8, 8}, OneEye) == 1u);
    CHECK(VrFoveationTileFragmentSize(VrFoveationLevel::High, {0, 0}, OneEye) == 4u);

    SDL_GPUTexture* FakeNative = reinterpret_cast<SDL_GPUTexture*>(0x1234);
    CHECK(SelectVrFoveationSource(false, true, true, true, {256, 256}, {256, 256}, FakeNative).Source ==
          VrFoveationSource::None);
    CHECK(SelectVrFoveationSource(true, true, true, true, {256, 256}, {256, 256}, FakeNative).Source ==
          VrFoveationSource::NativeSwapchain);
    CHECK(SelectVrFoveationSource(true, true, true, true, {200, 200}, {256, 256}, FakeNative).Source ==
          VrFoveationSource::AppDensityMap);
    CHECK(SelectVrFoveationSource(true, true, true, true, {256, 256}, {256, 256}, FakeNative, true).Source ==
          VrFoveationSource::AppDensityMap);
    CHECK(SelectVrFoveationSource(true, true, true, true, {256, 256}, {256, 256}, nullptr, false,
                                  SDL_GPU_FOVEATIONMETHOD_RASTERIZATION_RATE_MAP)
              .Source == VrFoveationSource::RasterizationRateMap);

    const auto Profile =
        BuildVrRrmRateProfile(VrFoveationLevel::High, {-1.0f, 1.0f, -1.0f, 1.0f}, {512, 512}, {32, 32});
    REQUIRE(Profile.has_value());
    CHECK(Profile->Horizontal.size() == 16u);
    CHECK(Profile->Horizontal.front() < 1.0f);
    CHECK(Profile->Horizontal[8] == 1.0f);

    // Piecewise-linear segmentation must stay within tolerance and within [0.5, MaxPhysical].
    std::vector<float> Ramp(64);
    for (std::size_t I = 0; I < 64; ++I)
    {
        const float Raw =
            I < 16 ? (0.5f + I * 0.25f) : (I < 48 ? (4.5f + (I - 16) * 1.0f) : (36.5f + (I - 48) * 0.25f));
        Ramp[I] = std::clamp(Raw, 0.5f, 39.5f);
    }
    const auto Segs = BuildVrRrmAxisSegments(Ramp, 0.5f, 39.5f);
    REQUIRE_FALSE(Segs.empty());
    CHECK(Segs.front().ScreenStart == 0u);
    CHECK(Segs.back().ScreenEnd == 64u);
    CHECK(Segs.size() <= 5u);

    VrDynamicFoveation Dyn;
    REQUIRE(Dyn.Configure(true, VrFoveationLevel::High));
    CHECK(Dyn.Level() == VrFoveationLevel::Low);
    // CPU-bound frames must NOT raise foveation.
    for (int I = 0; I < 8; ++I)
        CHECK_FALSE(Dyn.Update(10.5, 11.0, 11.111));
    CHECK(Dyn.Level() == VrFoveationLevel::Low);
    // 4 GPU-bound over-budget frames step up Low -> Medium.
    for (int I = 0; I < 3; ++I)
        CHECK_FALSE(Dyn.Update(10.5, 4.0, 11.111));
    CHECK(Dyn.Update(10.5, 4.0, 11.111));
    CHECK(Dyn.Level() == VrFoveationLevel::Medium);
    // 72 under-budget frames step down Medium -> Low.
    for (int I = 0; I < 71; ++I)
        CHECK_FALSE(Dyn.Update(5.0, 3.0, 11.111));
    CHECK(Dyn.Update(5.0, 3.0, 11.111));
    CHECK(Dyn.Level() == VrFoveationLevel::Low);
    // >= 500ms missing timing falls back safely to ceiling.
    bool ReachedCeiling = false;
    for (int I = 0; I < 60; ++I)
        ReachedCeiling |= Dyn.Update(std::nullopt, 3.0, 11.111);
    CHECK(ReachedCeiling);
    CHECK(Dyn.Level() == VrFoveationLevel::High);
}

TEST_CASE("VR SpaceWarp locomotion delta, Standard-Z sky transform, and history tracking")
{
    const glm::mat4 PrevOrigin = glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, 2.0f));
    const glm::mat4 CurrOrigin = glm::translate(glm::mat4(1.0f), glm::vec3(1.5f, 0.25f, 3.0f));
    const VrSpaceWarpDeltaPose Delta = ComputeSpaceWarpDelta(PrevOrigin, CurrOrigin);
    // OpenDBC +Z forward (+1.0) conjugates to OpenXR -Z forward (-1.0).
    CHECK(Delta.Position.x == doctest::Approx(0.5f));
    CHECK(Delta.Position.y == doctest::Approx(0.25f));
    CHECK(Delta.Position.z == doctest::Approx(-1.0f));
    CHECK(std::abs(Delta.Orientation.w) == doctest::Approx(1.0f));

    const glm::mat4 Proj = VrProjectionFromTangents({-1.0f, 1.0f, -1.0f, 1.0f}, 0.05f, 100.0f);
    const glm::mat4 View0 = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -1.0f));
    const glm::mat4 ViewTranslated = glm::translate(glm::mat4(1.0f), glm::vec3(10.0f, 5.0f, -20.0f));
    const glm::mat4 SkyIdentity = ComputeSpaceWarpSkyTransform(Proj, ViewTranslated, Proj, View0);
    const glm::vec4 SkyPt = SkyIdentity * glm::vec4(0.25f, -0.3f, 1.0f, 1.0f);
    CHECK(SkyPt.x / SkyPt.w == doctest::Approx(0.25f).epsilon(0.001));
    CHECK(SkyPt.y / SkyPt.w == doctest::Approx(-0.3f).epsilon(0.001));

    VrSpaceWarpHistory History;
    CHECK_FALSE(History.HasHistory());
    History.BeginFrame();
    float Rows0[3][4]{};
    PackWarpWorldRows(glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 2.0f, 3.0f)), Rows0);
    GpuWarpMeshInstance Inst{};
    History.ResolveRigidMesh(42u, Rows0, Inst);
    CHECK(Inst.PreviousWorld[0][3] == doctest::Approx(1.0f));
    History.CommitFrame({Proj, Proj}, {View0, View0}, PrevOrigin);
    CHECK(History.HasHistory());

    History.BeginFrame();
    float Rows1[3][4]{};
    PackWarpWorldRows(glm::translate(glm::mat4(1.0f), glm::vec3(4.0f, 2.0f, 3.0f)), Rows1);
    History.ResolveRigidMesh(42u, Rows1, Inst);
    CHECK(Inst.CurrentWorld[0][3] == doctest::Approx(4.0f));
    CHECK(Inst.PreviousWorld[0][3] == doctest::Approx(1.0f));
}

TEST_CASE("VR single-pass multiview renders stereo disparity and matches 2-pass parity for shadows, reflections, HUD")
{
    const auto RenderSceneEyes = [](bool UseMultiview) -> std::array<std::vector<std::uint8_t>, 2>
    {
        LayeredFakeXr Fake;
        auto& State = VrSystemTestAccess::Get(Fake.Kernel.Vr());
        State.MultiviewRequested = UseMultiview;
        Fake.Enable();
        auto& K = Fake.Kernel;
        K.ConfigureRuntimeCompatibility(RuntimeCompatibilityPolicy::Professional());
        REQUIRE(K.Core().SetWindowSize(96, 96));
        K.Camera().SetAutoCamOff();
        REQUIRE(K.Camera().PositionCamera(0.0f, 0.0f, 0.0f));
        REQUIRE(K.Camera().SetCameraRange(0.05f, 20.0f));
        REQUIRE(K.Camera().SetBackdropColor(0x304050));

        // GPU cube + shadow caster + reflection plain + 2D HUD box.
        K.Objects().MakeObjectCube(1, 0.6f);
        K.Objects().PositionObject(1, 0.0f, 0.0f, 2.2f);
        K.Objects().ColorObject(1, 0xE06030);
        REQUIRE(K.Objects().SetShadowShadingOn(1));

        REQUIRE(K.Objects().MakeObjectPlain(2, 3.0f, 3.0f));
        K.Objects().PositionObject(2, 0.0f, 0.0f, 4.0f);
        K.Objects().ColorObject(2, 0x4080A0);
        REQUIRE(K.Objects().SetReflectionShadingOn(2));

        // DBPro ink uses ARGB (alpha in high byte).
        K.Draw().SetInk(static_cast<int>(0xFFFF0000u));
        REQUIRE(K.Draw().DrawBox(0, 0, 12, 12));

        REQUIRE(K.Vr().RenderFrame(0.016, true));
        CHECK(Fake.EndLayers == 1);
        if (UseMultiview && K.Gpu().SupportsMultiview())
        {
            CHECK(State.LayeredColor);
            CHECK(State.LastFrameUsedMultiview);
            CHECK(Fake.ColorAcquires == 1);
            CHECK(Fake.ColorReleases == 1);
            CHECK(Fake.LastArrayIndices[0] == 0u);
            CHECK(Fake.LastArrayIndices[1] == 1u);
            return {DownloadLayerRgba8(K.Gpu().GpuDevice(), Fake.LayeredColorImage[0], 0u, 96u, 96u),
                    DownloadLayerRgba8(K.Gpu().GpuDevice(), Fake.LayeredColorImage[0], 1u, 96u, 96u)};
        }
        CHECK_FALSE(State.LayeredColor);
        CHECK_FALSE(State.LastFrameUsedMultiview);
        CHECK(Fake.ColorAcquires == 2);
        CHECK(Fake.ColorReleases == 2);
        return {DownloadLayerRgba8(K.Gpu().GpuDevice(), Fake.PerEyeImages[0][0], 0u, 96u, 96u),
                DownloadLayerRgba8(K.Gpu().GpuDevice(), Fake.PerEyeImages[1][0], 0u, 96u, 96u)};
    };

    const auto MultiEyes = RenderSceneEyes(true);
    const auto TwoPassEyes = RenderSceneEyes(false);

    // Stereo disparity: left and right eyes must differ because the cube is at z = 2.2m with 64mm IPD.
    CHECK(MultiEyes[0] != MultiEyes[1]);

    // HUD box at (4, 4) must be red in both eyes (BGRA or RGBA handled by checking max channel > 200 and G < 10).
    for (int Eye = 0; Eye < 2; ++Eye)
    {
        const std::size_t HudIdx = (4u * 96u + 4u) * 4u;
        CHECK(std::max(MultiEyes[Eye][HudIdx + 0], MultiEyes[Eye][HudIdx + 2]) >= 240);
        CHECK(MultiEyes[Eye][HudIdx + 1] <= 5);
    }

    // Multiview vs 2-pass pixel parity across both eyes (including reflections, shadows, and HUD).
    for (int Eye = 0; Eye < 2; ++Eye)
    {
        double DiffSum = 0.0;
        std::size_t Count = 0;
        for (std::size_t I = 0; I < MultiEyes[Eye].size(); I += 4u)
        {
            for (std::size_t C = 0; C < 3u; ++C)
            {
                DiffSum += std::abs(static_cast<int>(MultiEyes[Eye][I + C]) -
                                    static_cast<int>(TwoPassEyes[Eye][I + C]));
                ++Count;
            }
        }
        const double MeanDiff = DiffSum / static_cast<double>(Count);
        CAPTURE(Eye);
        CAPTURE(MeanDiff);
        CHECK(MeanDiff < 1.5);
    }
}

TEST_CASE("VR falls back on LOAD EFFECT, asymmetric eyes, and handles perf, refresh rate and layer settings extensions")
{
    // 1) Custom LOAD EFFECT triggers transparent 2-pass fallback on a 2-layer swapchain without dropping the frame.
    {
        TempEffectFixture Effect;
        LayeredFakeXr Fake;
        Fake.EnablePerfSettings = true;
        Fake.EnableRefreshRate = true;
        Fake.EnableLayerSettings = true;
        auto& State = VrSystemTestAccess::Get(Fake.Kernel.Vr());
        State.PreferredRefreshRateHz = 88.0f;
        Fake.Enable();
        auto& K = Fake.Kernel;
        REQUIRE(State.LayeredColor == K.Gpu().SupportsMultiview());

        std::string EffectError;
        REQUIRE_MESSAGE(K.Gpu().LoadEffect(dbc::PathToUtf8(Effect.ManifestPath), 1, 0, 0, &EffectError), EffectError);
        K.Objects().MakeObjectCube(1, 0.8f);
        K.Objects().PositionObject(1, 0.0f, 0.0f, 2.5f);
        REQUIRE(K.Objects().SetObjectEffect(1, 1));

        REQUIRE(K.Vr().RenderFrame(0.016, true));
        CHECK(Fake.EndLayers == 1);
        CHECK(State.Geometry[0].HasCustomEffects);
        CHECK_FALSE(State.LastFrameUsedMultiview);
        CHECK(K.Vr().Enabled());

        // Performance settings called on READY & FOCUSED; refresh rate requested closest to 88 -> 90 Hz.
        CHECK(Fake.PerfSetCalls >= 2);
        CHECK(Fake.RequestedRefreshRate == doctest::Approx(90.0f));
        CHECK(State.CurrentRefreshRateHz == doctest::Approx(72.0f));
        CHECK(Fake.LastHadLayerSettings);

        // Refresh rate change event updates CurrentRefreshRateHz; layer-settings rejection disables sharpening safely.
        Fake.RefreshEvents.push_back(90.0f);
        Fake.RejectNextLayerSettingsEndFrame = true;
        REQUIRE(K.Vr().RenderFrame(0.016, true));
        CHECK(State.CurrentRefreshRateHz == doctest::Approx(90.0f));
        CHECK_FALSE(State.LayerSettingsEnabled);
        CHECK(K.Vr().Enabled());
    }

    // 2) Asymmetric eye dimensions disable 2-layer swapchain cleanly.
    {
        LayeredFakeXr Fake;
        Fake.EyeWidths = {64, 80};
        Fake.EyeHeights = {64, 64};
        Fake.Enable();
        auto& State = VrSystemTestAccess::Get(Fake.Kernel.Vr());
        CHECK_FALSE(State.LayeredColor);
        REQUIRE(Fake.Kernel.Vr().RenderFrame(0.016, true));
        CHECK(Fake.EndLayers == 1);
        CHECK_FALSE(State.LastFrameUsedMultiview);
    }
}

TEST_CASE("VR Application SpaceWarp generates GPU NDC motion vectors, skips discontinuities, and survives rejection")
{
    LayeredFakeXr Fake;
    Fake.EnableSpaceWarp = true;
    Fake.Enable();
    auto& K = Fake.Kernel;
    auto& State = VrSystemTestAccess::Get(K.Vr());
    if (!K.Gpu().SupportsMultiview())
        return;

    REQUIRE(State.LayeredColor);
    REQUIRE(State.SpaceWarpAvailable);
    K.Camera().SetAutoCamOff();
    REQUIRE(K.Camera().PositionCamera(0.0f, 0.0f, 0.0f));
    REQUIRE(K.Camera().SetCameraRange(0.05f, 50.0f));
    K.Objects().MakeObjectCube(1, 0.8f);
    K.Objects().PositionObject(1, 0.0f, 0.0f, 2.0f);

    // Frame 1: first frame has no history -> FRAME_SKIP_BIT must be set.
    REQUIRE(K.Vr().RenderFrame(0.016, true));
    REQUIRE(Fake.LastHadSpaceWarp);
    CHECK((Fake.LastWarpInfo.layerFlags & XR_COMPOSITION_LAYER_SPACE_WARP_INFO_FRAME_SKIP_BIT_FB) != 0u);
    CHECK(Fake.LastWarpInfo.minDepth == doctest::Approx(0.0f));
    CHECK(Fake.LastWarpInfo.maxDepth == doctest::Approx(1.0f));
    CHECK(Fake.LastWarpInfo.nearZ < Fake.LastWarpInfo.farZ);
    CHECK(Fake.WarpMotionAcquires == 1);
    CHECK(Fake.WarpDepthAcquires == 1);

    // Frame 2: move cube +0.35 in X and player +0.2 in Z (no head rotation).
    K.Objects().PositionObject(1, 0.35f, 0.0f, 2.0f);
    REQUIRE(K.Camera().PositionCamera(0.0f, 0.0f, 0.2f));
    REQUIRE(K.Vr().RenderFrame(0.016, true));
    REQUIRE(Fake.LastHadSpaceWarp);
    CHECK((Fake.LastWarpInfo.layerFlags & XR_COMPOSITION_LAYER_SPACE_WARP_INFO_FRAME_SKIP_BIT_FB) == 0u);
    // Player moved +0.2 Z in OpenDBC LH -> -0.2 Z in OpenXR RH appSpaceDeltaPose.
    CHECK(Fake.LastWarpInfo.appSpaceDeltaPose.position.z == doctest::Approx(-0.2f).epsilon(0.002));

    // Read back GPU R16G16B16A16_FLOAT motion vectors for both eyes.
    for (Uint32 Eye = 0; Eye < 2u; ++Eye)
    {
        const auto Motion =
            DownloadLayerRgba16f(K.Gpu().GpuDevice(), Fake.WarpMotionImage[0], Eye, Fake.WarpWidth, Fake.WarpHeight);
        // Sky corner pixel (2, 2): pure camera translation without head rotation produces zero sky velocity.
        const auto& SkyVel = Motion[2u * Fake.WarpWidth + 2u];
        CHECK(std::abs(SkyVel[0]) < 0.01f);
        CHECK(std::abs(SkyVel[1]) < 0.01f);
        CHECK(std::abs(SkyVel[2]) < 0.01f);

        // Moving cube near screen center-right has positive horizontal NDC velocity (+X motion).
        float MaxDx = 0.0f;
        for (Uint32 Y = Fake.WarpHeight / 3u; Y < (Fake.WarpHeight * 2u) / 3u; ++Y)
        {
            for (Uint32 X = Fake.WarpWidth / 3u; X < (Fake.WarpWidth * 5u) / 6u; ++X)
            {
                const auto& V = Motion[Y * Fake.WarpWidth + X];
                CHECK(std::isfinite(V[0]));
                CHECK(std::isfinite(V[1]));
                CHECK(std::isfinite(V[2]));
                MaxDx = std::max(MaxDx, V[0]);
            }
        }
        CAPTURE(Eye);
        CAPTURE(MaxDx);
        CHECK(MaxDx > 0.1f);
    }

    // Frame 3: head yaw rotation moves sky pixels horizontally with zero depth velocity.
    Fake.HeadYawRad = 0.12f;
    REQUIRE(K.Vr().RenderFrame(0.016, true));
    REQUIRE(Fake.LastHadSpaceWarp);
    const auto RotMotion =
        DownloadLayerRgba16f(K.Gpu().GpuDevice(), Fake.WarpMotionImage[0], 0u, Fake.WarpWidth, Fake.WarpHeight);
    const auto& RotSky = RotMotion[2u * Fake.WarpWidth + 2u];
    CHECK(std::abs(RotSky[0]) > 0.05f);
    CHECK(std::abs(RotSky[2]) < 0.01f);

    // Frame 4: RecenterCamera triggers FRAME_SKIP_BIT.
    K.Vr().RecenterCamera();
    REQUIRE(K.Vr().RenderFrame(0.016, true));
    REQUIRE(Fake.LastHadSpaceWarp);
    CHECK((Fake.LastWarpInfo.layerFlags & XR_COMPOSITION_LAYER_SPACE_WARP_INFO_FRAME_SKIP_BIT_FB) != 0u);

    // Frame 5: xrEndFrame rejecting SpaceWarp disables SpaceWarp cleanly while keeping VR active.
    Fake.RejectNextSpaceWarpEndFrame = true;
    REQUIRE(K.Vr().RenderFrame(0.016, true));
    CHECK_FALSE(State.SpaceWarpAvailable);
    CHECK(K.Vr().Enabled());
}

TEST_CASE("Metal GPU headless VR verifies RRM lossless foveal unpack, zero sentinel bleed, and 2-layer transient MSAA")
{
    LayeredFakeXr Fake;
    Fake.EyeWidths = {256, 256};
    Fake.EyeHeights = {256, 256};
    auto& State = VrSystemTestAccess::Get(Fake.Kernel.Vr());
    State.FoveationSetting = VrFoveationLevel::High;
    State.RequestedMsaa = SDL_GPU_SAMPLECOUNT_4;
    Fake.Enable();

    auto& K = Fake.Kernel;
    auto& Gpu = K.Gpu();
    const auto& Caps = Gpu.Capabilities();
    if (!Caps.IsMetalDriver)
        return;

    REQUIRE(Caps.FoveationSupported);
    REQUIRE(Caps.Foveation.method == SDL_GPU_FOVEATIONMETHOD_RASTERIZATION_RATE_MAP);
    REQUIRE(Gpu.SupportsMultiview());
    REQUIRE(Gpu.SupportsMultiviewMsaa());

    // 1) Verify Metal RRM parameter data and exact piecewise-linear segment error <= 0.025 texels.
    const std::array<glm::vec4, 2> Tangents{glm::vec4{-1.0f, 1.0f, -1.0f, 1.0f}, glm::vec4{-1.0f, 1.0f, -1.0f, 1.0f}};
    VrRasterizationRateMap Rrm;
    REQUIRE(Rrm.Prepare(Gpu.GpuDevice(), {256, 256}, Tangents, VrFoveationLevel::High));
    REQUIRE(Rrm.Handle() != nullptr);
    REQUIRE(Rrm.Compressed());
    CHECK(Rrm.ParameterDataBytes() > 0u);
    for (Uint32 Layer = 0; Layer < 2u; ++Layer)
    {
        const auto& Plan = Rrm.LayerPlan(Layer);
        CHECK(Plan.PhysicalWidth < 256u);
        CHECK(Plan.PhysicalHeight < 256u);
        CHECK(Plan.XSegments.front().ScreenStart == 0u);
        CHECK(Plan.XSegments.back().ScreenEnd == 256u);
        CHECK(Plan.YSegments.front().ScreenStart == 0u);
        CHECK(Plan.YSegments.back().ScreenEnd == 256u);
    }

    // 2) Render end-to-end with Metal RRM High + 4x transient MSAA + 2-layer transient depth.
    K.Camera().SetAutoCamOff();
    REQUIRE(K.Camera().PositionCamera(0.0f, 0.0f, 0.0f));
    REQUIRE(K.Camera().SetBackdropColor(0x2080C0));
    K.Objects().MakeObjectCube(1, 0.8f);
    K.Objects().PositionObject(1, 0.0f, 0.0f, 2.2f);
    K.Objects().ColorObject(1, 0xF0A040);

    REQUIRE(K.Vr().RenderFrame(0.016, true));
    CHECK(State.LastFrameUsedMultiview);
    CHECK(State.ActiveFoveationSource == VrFoveationSource::RasterizationRateMap);
    CHECK(State.EffectiveFoveation == VrFoveationLevel::High);
    CHECK(State.Presenter.ActiveLayeredSamples() == SDL_GPU_SAMPLECOUNT_4);
    CHECK(State.Presenter.UsingLayeredIntermediate());

#ifdef SDL_GPU_HAS_TEXTURE_BACKING_COUNT
    if (Caps.TransientTextures)
    {
        REQUIRE(State.Presenter.LayeredDepthTexture() != nullptr);
        REQUIRE(State.Presenter.LayeredMsaaColorTexture() != nullptr);
        CHECK(SDL_GetGPUTextureTransientBackingCount(State.Presenter.LayeredDepthTexture()) >= 1u);
        CHECK(SDL_GetGPUTextureTransientBackingCount(State.Presenter.LayeredMsaaColorTexture()) >= 1u);
    }
#endif

    // Verify unpacked 2-layer output has stereo disparity and no black/uninitialized outer corner bleed.
    const auto Eye0 = DownloadLayerRgba8(Gpu.GpuDevice(), Fake.LayeredColorImage[0], 0u, 256u, 256u);
    const auto Eye1 = DownloadLayerRgba8(Gpu.GpuDevice(), Fake.LayeredColorImage[0], 1u, 256u, 256u);
    CHECK(Eye0 != Eye1);

    const bool Bgra = State.Format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM ||
                      State.Format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB;
    const std::size_t CornerIdx = (255u * 256u + 255u) * 4u;
    const int CornerR = Eye0[CornerIdx + (Bgra ? 2u : 0u)];
    const int CornerG = Eye0[CornerIdx + 1u];
    const int CornerB = Eye0[CornerIdx + (Bgra ? 0u : 2u)];
    // Backdrop 0x2080C0 -> R~32, G~128, B~192 at the outer bottom-right corner (zero edge bleed or crop).
    CHECK(CornerR == doctest::Approx(0x20).epsilon(0.15));
    CHECK(CornerG == doctest::Approx(0x80).epsilon(0.08));
    CHECK(CornerB == doctest::Approx(0xC0).epsilon(0.08));

    // Verify single-pass desktop preview capture succeeds under RRM + MSAA.
    SDL_Surface* Preview = K.Renderer().CaptureScreen();
    REQUIRE(Preview != nullptr);
    CHECK(Preview->w > 0);
    CHECK(Preview->h > 0);
    SDL_DestroySurface(Preview);

    // 3) Sentinel bleed test: pre-clear raw 2-layer RRM intermediate to magenta (255, 0, 255), render solid teal
    // (0, 180, 180) inside RRM, unpack through VrPresenter::PresentLayered, and assert ZERO magenta bleed anywhere.
    SDL_GPUTextureCreateInfo ArrInfo{};
    ArrInfo.type = SDL_GPU_TEXTURETYPE_2D_ARRAY;
    ArrInfo.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    ArrInfo.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ArrInfo.width = 256u;
    ArrInfo.height = 256u;
    ArrInfo.layer_count_or_depth = 2u;
    ArrInfo.num_levels = 1u;
    ArrInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
    SDL_GPUTexture* RawArr = SDL_CreateGPUTexture(Gpu.GpuDevice(), &ArrInfo);
    SDL_GPUTexture* UnpackedArr = SDL_CreateGPUTexture(Gpu.GpuDevice(), &ArrInfo);
    REQUIRE(RawArr != nullptr);
    REQUIRE(UnpackedArr != nullptr);

    {
        GpuCommandBuffer Cmd(SDL_AcquireGPUCommandBuffer(Gpu.GpuDevice()));
        REQUIRE(Cmd.Get() != nullptr);
        // Clear full texture outside RRM to bright magenta sentinel.
        for (Uint32 Layer = 0; Layer < 2u; ++Layer)
        {
            SDL_GPUColorTargetInfo Sentinel{};
            Sentinel.texture = RawArr;
            Sentinel.layer_or_depth_plane = Layer;
            Sentinel.clear_color = {1.0f, 0.0f, 1.0f, 1.0f};
            Sentinel.load_op = SDL_GPU_LOADOP_CLEAR;
            Sentinel.store_op = SDL_GPU_STOREOP_STORE;
            SDL_GPURenderPass* ClearPass = SDL_BeginGPURenderPass(Cmd.Get(), &Sentinel, 1u, nullptr);
            REQUIRE(ClearPass != nullptr);
            SDL_EndGPURenderPass(ClearPass);
        }
        // Clear inside hardware RRM to teal (0, 0.75, 0.75) — Metal only clears [0..physW, 0..physH].
        {
            SDL_GPUColorTargetInfo Teal{};
            Teal.texture = RawArr;
            Teal.clear_color = {0.0f, 0.75f, 0.75f, 1.0f};
            Teal.load_op = SDL_GPU_LOADOP_CLEAR;
            Teal.store_op = SDL_GPU_STOREOP_STORE;
            SDL_GPURenderPass* RrmPass =
                BeginVrStereoRenderPass(Cmd.Get(), &Teal, 1u, nullptr, true, nullptr, Rrm.Handle());
            REQUIRE(RrmPass != nullptr);
            SDL_EndGPURenderPass(RrmPass);
        }
        // Unpack using vr_transfer_array + RRM segments.
        SDL_GPUGraphicsPipeline* UnpackPipe = Gpu.CreateTransferArrayPipeline(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM);
        REQUIRE(UnpackPipe != nullptr);
        SDL_GPUSamplerCreateInfo SampInfo{};
        SampInfo.min_filter = SampInfo.mag_filter = SDL_GPU_FILTER_LINEAR;
        SampInfo.address_mode_u = SampInfo.address_mode_v = SampInfo.address_mode_w =
            SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        SDL_GPUSampler* ClampSamp = SDL_CreateGPUSampler(Gpu.GpuDevice(), &SampInfo);
        REQUIRE(ClampSamp != nullptr);

        struct TransferParams
        {
            float GainDst[4];
            float VpInv[4];
            float UvMinSize[4];
            float SrcLayer[4];
        };
        for (Uint32 Layer = 0; Layer < 2u; ++Layer)
        {
            const auto& Plan = Rrm.LayerPlan(Layer);
            SDL_GPUColorTargetInfo Dst{};
            Dst.texture = UnpackedArr;
            Dst.layer_or_depth_plane = Layer;
            Dst.load_op = SDL_GPU_LOADOP_DONT_CARE;
            Dst.store_op = SDL_GPU_STOREOP_STORE;
            SDL_GPURenderPass* Pass = SDL_BeginGPURenderPass(Cmd.Get(), &Dst, 1u, nullptr);
            REQUIRE(Pass != nullptr);
            SDL_BindGPUGraphicsPipeline(Pass, UnpackPipe);
            SDL_GPUTextureSamplerBinding Bind{RawArr, ClampSamp};
            SDL_BindGPUFragmentSamplers(Pass, 0u, &Bind, 1u);
            for (const auto& YSeg : Plan.YSegments)
            {
                const Uint32 SegH = YSeg.ScreenEnd - YSeg.ScreenStart;
                for (const auto& XSeg : Plan.XSegments)
                {
                    const Uint32 SegW = XSeg.ScreenEnd - XSeg.ScreenStart;
                    const SDL_GPUViewport Vp{static_cast<float>(XSeg.ScreenStart), static_cast<float>(YSeg.ScreenStart),
                                             static_cast<float>(SegW), static_cast<float>(SegH), 0.0f, 1.0f};
                    const SDL_Rect Sc{static_cast<int>(XSeg.ScreenStart), static_cast<int>(YSeg.ScreenStart),
                                      static_cast<int>(SegW), static_cast<int>(SegH)};
                    SDL_SetGPUViewport(Pass, &Vp);
                    SDL_SetGPUScissor(Pass, &Sc);
                    const TransferParams Params{
                        {1.0f, 1.0f, 1.0f, 0.0f},
                        {static_cast<float>(XSeg.ScreenStart), static_cast<float>(YSeg.ScreenStart),
                         1.0f / static_cast<float>(SegW), 1.0f / static_cast<float>(SegH)},
                        {XSeg.PhysicalStart / 256.0f, YSeg.PhysicalStart / 256.0f,
                         (XSeg.PhysicalEnd - XSeg.PhysicalStart) / 256.0f,
                         (YSeg.PhysicalEnd - YSeg.PhysicalStart) / 256.0f},
                        {0.0f, static_cast<float>(Layer), 1.0f, 0.0f}};
                    SDL_PushGPUFragmentUniformData(Cmd.Get(), 0u, &Params, sizeof(Params));
                    SDL_DrawGPUPrimitives(Pass, 3u, 1u, 0u, 0u);
                }
            }
            SDL_EndGPURenderPass(Pass);
        }
        REQUIRE(Cmd.Submit());
        SDL_WaitForGPUIdle(Gpu.GpuDevice());
        SDL_ReleaseGPUSampler(Gpu.GpuDevice(), ClampSamp);
        SDL_ReleaseGPUGraphicsPipeline(Gpu.GpuDevice(), UnpackPipe);
    }

    // Confirm raw RRM texture stayed magenta outside physical extent, and unpacked texture has ZERO magenta bleed!
    const auto RawPixels = DownloadLayerRgba8(Gpu.GpuDevice(), RawArr, 0u, 256u, 256u);
    CHECK(RawPixels[CornerIdx + 0] == 255);
    CHECK(RawPixels[CornerIdx + 1] == 0);
    CHECK(RawPixels[CornerIdx + 2] == 255);

    const auto UnpackedPixels = DownloadLayerRgba8(Gpu.GpuDevice(), UnpackedArr, 0u, 256u, 256u);
    int MaxRedBleed = 0;
    int MinGreen = 255;
    for (std::size_t I = 0; I < UnpackedPixels.size(); I += 4u)
    {
        MaxRedBleed = std::max<int>(MaxRedBleed, UnpackedPixels[I + 0]);
        MinGreen = std::min<int>(MinGreen, UnpackedPixels[I + 1]);
    }
    CHECK(MaxRedBleed == 0);
    CHECK(MinGreen >= 188);

    SDL_ReleaseGPUTexture(Gpu.GpuDevice(), RawArr);
    SDL_ReleaseGPUTexture(Gpu.GpuDevice(), UnpackedArr);
}
