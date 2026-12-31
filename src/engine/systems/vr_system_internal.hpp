#pragma once

#include "renderer_system.hpp"
#include "vr_foveation.hpp"
#include "vr_multiview.hpp"
#include "vr_presenter.hpp"
#include "vr_spacewarp.hpp"
#include "vr_system.hpp"

#include <vector>

#if defined(OPENDBC_OPENXR)
#define XR_NO_PROTOTYPES
#include <openxr/openxr.h>

// SDL must see the complete OpenXR types before declaring its interop functions.
#include <SDL3/SDL_openxr.h>

// clang-format off
#define DBC_XR_FUNCTIONS(F) \
    F(xrGetSystemProperties) \
    F(xrEnumerateViewConfigurationViews) \
    F(xrEnumerateEnvironmentBlendModes) \
    F(xrEnumerateReferenceSpaces) \
    F(xrCreateReferenceSpace) \
    F(xrDestroySpace) \
    F(xrLocateSpace) \
    F(xrPollEvent) \
    F(xrBeginSession) \
    F(xrEndSession) \
    F(xrDestroySession) \
    F(xrWaitFrame) \
    F(xrBeginFrame) \
    F(xrEndFrame) \
    F(xrLocateViews) \
    F(xrAcquireSwapchainImage) \
    F(xrWaitSwapchainImage) \
    F(xrReleaseSwapchainImage) \
    F(xrEnumerateSwapchainImages) \
    F(xrStringToPath) \
    F(xrCreateActionSet) \
    F(xrDestroyActionSet) \
    F(xrCreateAction) \
    F(xrSuggestInteractionProfileBindings) \
    F(xrAttachSessionActionSets) \
    F(xrCreateActionSpace) \
    F(xrSyncActions) \
    F(xrGetActionStatePose)
// clang-format on
#endif

namespace dbc
{
    struct VrSystem::Impl
    {
        explicit Impl(EngineKernel& Value) : Kernel(Value), Presenter(Value) {}

        EngineKernel& Kernel;
        VrPresenter Presenter;
        VrTracking Tracking;
        VrTrackingSpace FallbackSpace = VrTrackingSpace::Local;
        VrPreviewMode Preview = VrPreviewMode::Both;
        SDL_GPUDevice* Device = nullptr;
        bool Capable = false;
        bool Supported = false;
        bool Enabled = false;
        bool Running = false;
        bool Focused = false;
        bool WarnedRecenter = false;
        int WarnedSpace = -1;
        bool WarnedUnavailable = false;
        bool WarnedMirror = false;
        std::array<PreparedViewGeometry, 2> Geometry;

        // Runtime configuration & active telemetry (configurable via OPENDBC_VR_* env vars or tests).
        bool MultiviewRequested = true;
        bool MultiviewRuntimeFailed = false;
        bool LastFrameUsedMultiview = false;
        VrFoveationLevel FoveationSetting = VrFoveationLevel::Auto;
        VrFoveationLevel EffectiveFoveation = VrFoveationLevel::Off;
        VrFoveationSource ActiveFoveationSource = VrFoveationSource::None;
        bool NativeFoveationFallbackForced = false;
        SDL_GPUSampleCount RequestedMsaa = SDL_GPU_SAMPLECOUNT_1;
        bool SpaceWarpRequested = true;
        float PreferredRefreshRateHz = 0.0f;
        float CurrentRefreshRateHz = 0.0f;
        std::vector<float> SupportedRefreshRates;
        bool OverridesApplied = false;

        // Foveation and SpaceWarp state.
        VrDynamicFoveation DynamicFoveation;
        VrFoveationMap FoveationMap;
        VrRasterizationRateMap RasterizationRateMap;
        VrSpaceWarpHistory SpaceWarpHistory;
        VrSpaceWarpDeltaPose SpaceWarpDelta{};
        bool SpaceWarpSkipNextFrame = true;
        bool SpaceWarpSkipThisFrame = false;
        bool SpaceWarpRenderedThisFrame = false;
        float SpaceWarpNearZ = 0.05f;
        float SpaceWarpFarZ = 1000.0f;

#if defined(OPENDBC_OPENXR)
        struct Operations
        {
#define DBC_XR_DECLARE(Name) PFN_##Name Name = nullptr;
            DBC_XR_FUNCTIONS(DBC_XR_DECLARE)
#undef DBC_XR_DECLARE
            // Optional OpenXR extension entry points (nullable).
            PFN_xrPerfSettingsSetPerformanceLevelEXT xrPerfSettingsSetPerformanceLevelEXT = nullptr;
            PFN_xrEnumerateDisplayRefreshRatesFB xrEnumerateDisplayRefreshRatesFB = nullptr;
            PFN_xrGetDisplayRefreshRateFB xrGetDisplayRefreshRateFB = nullptr;
            PFN_xrRequestDisplayRefreshRateFB xrRequestDisplayRefreshRateFB = nullptr;
            PFN_xrCreateFoveationProfileFB xrCreateFoveationProfileFB = nullptr;
            PFN_xrDestroyFoveationProfileFB xrDestroyFoveationProfileFB = nullptr;
            PFN_xrUpdateSwapchainFB xrUpdateSwapchainFB = nullptr;

            decltype(&SDL_CreateGPUXRSession) CreateSession = SDL_CreateGPUXRSession;
            decltype(&SDL_GetGPUXRSwapchainFormats) Formats = SDL_GetGPUXRSwapchainFormats;
            decltype(&SDL_CreateGPUXRSwapchain) CreateSwapchain = SDL_CreateGPUXRSwapchain;
            decltype(&SDL_DestroyGPUXRSwapchain) DestroySwapchain = SDL_DestroyGPUXRSwapchain;
            decltype(&SDL_GetGPUXRSwapchainFoveationTexture) GetSwapchainFoveationTexture =
                SDL_GetGPUXRSwapchainFoveationTexture;
        } Calls;

        struct Extensions
        {
            bool Metal = false;
            bool Vulkan = false;
            bool FoveationVulkan = false;
            bool SpaceWarp = false;
            bool PerformanceSettings = false;
            bool DisplayRefreshRate = false;
            bool LayerSettings = false;
            bool LocalFloor = false;
        } Ext;

        XrInstance Instance = XR_NULL_HANDLE;
        XrSystemId System = XR_NULL_SYSTEM_ID;
        XrSession Session = XR_NULL_HANDLE;
        XrSpace Space = XR_NULL_HANDLE;
        XrSpace ViewSpace = XR_NULL_HANDLE;
        XrActionSet ActionSet = XR_NULL_HANDLE;
        XrAction Grip = XR_NULL_HANDLE;
        std::array<XrPath, 2> Hands{};
        std::array<XrSpace, 2> GripSpaces{};
        std::array<XrSwapchain, 2> Swapchains{};
        std::array<SDL_GPUTexture**, 2> Images{};
        std::array<Uint32, 2> ImageCounts{};
        std::array<bool, 2> Acquired{};
        std::array<bool, 2> Waited{};
        bool LayeredColor = false;

        // Native XR_FB_foveation_vulkan swapchain state.
        bool NativeFoveationAvailable = false;
        bool FoveationProfileApplied = false;
        VrFoveationLevel AppliedNativeFoveation = VrFoveationLevel::Off;
        XrFoveationProfileFB FoveationProfile = XR_NULL_HANDLE;

        // XR_FB_space_warp 2-layer motion + depth swapchains (created lazily when running).
        bool SpaceWarpAvailable = false;
        SDL_GPUTextureFormat SpaceWarpMotionFormat = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
        SDL_GPUTextureFormat SpaceWarpDepthFormat = SDL_GPU_TEXTUREFORMAT_INVALID;
        Uint32 SpaceWarpWidth = 0;
        Uint32 SpaceWarpHeight = 0;
        XrSwapchain SpaceWarpMotionSwapchain = XR_NULL_HANDLE;
        SDL_GPUTexture** SpaceWarpMotionImages = nullptr;
        Uint32 SpaceWarpMotionImageCount = 0;
        bool SpaceWarpMotionAcquired = false;
        bool SpaceWarpMotionWaited = false;
        XrSwapchain SpaceWarpDepthSwapchain = XR_NULL_HANDLE;
        SDL_GPUTexture** SpaceWarpDepthImages = nullptr;
        Uint32 SpaceWarpDepthImageCount = 0;
        bool SpaceWarpDepthAcquired = false;
        bool SpaceWarpDepthWaited = false;

        // XR_FB_composition_layer_settings sharpening (auto-disabled if rejected by xrEndFrame).
        bool LayerSettingsEnabled = false;

        std::array<XrViewConfigurationView, 2> Configs{};
        std::array<XrView, 2> Views{};
        XrFrameState Frame{};
        SDL_GPUTextureFormat Format = SDL_GPU_TEXTUREFORMAT_INVALID;
        bool CopySource = true;
        bool Begun = false;
        XrTime SpaceChangeTime = 0;
        std::string Failure;

        void ApplyEnvOverrides();
        bool Check(XrResult Result, const char* Operation);
        bool InitializeSession();
        void ConfigureSpaceWarp(std::span<const SDL_GPUTextureFormat> Formats);
        void PrepareSpaceWarpSwapchains();
        void DestroySpaceWarpSwapchains();
        void DestroyNativeFoveationProfile();
        bool SyncNativeFoveationProfile(VrFoveationLevel Level);
        void ApplyPerformanceSettings(const char* Reason);
        void InitializeRefreshRates();
        void RequestPreferredRefreshRate();
        bool CreateSpace(VrTrackingSpace Mode);
        bool CreateActions();
        bool PollEvents();
        bool Locate();
        bool FinishFrame(bool Submitted);
        void UpdatePose(std::size_t Index, const XrSpaceLocation& Location, bool Active = true);
#endif
        void Disable();
        glm::mat4 Player() const;
    };
} // namespace dbc
