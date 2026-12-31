#include "camera_system.hpp"
#include "core_system.hpp"
#include "engine_kernel.hpp"
#include "gpu_command_buffer.hpp"
#include "graphics_device_system.hpp"
#include "log.hpp"
#include "path_utf8.hpp"
#include "vr_system_internal.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <string_view>

namespace dbc
{
    namespace
    {
        bool Invalid(std::string* Error, const char* Message)
        {
            if (Error)
                *Error = Message;
            return false;
        }

        std::string LowercaseCopy(std::string_view Value)
        {
            std::string Out;
            Out.reserve(Value.size());
            for (const unsigned char Ch : Value)
            {
                Out.push_back(static_cast<char>(std::tolower(Ch)));
            }
            return Out;
        }

        std::optional<bool> ParseEnvBool(const char* Name)
        {
            const char* Raw = SDL_getenv(Name);
            if (!Raw || Raw[0] == '\0')
                return std::nullopt;
            const std::string Value = LowercaseCopy(Raw);
            if (Value == "1" || Value == "true" || Value == "on" || Value == "yes")
                return true;
            if (Value == "0" || Value == "false" || Value == "off" || Value == "no")
                return false;
            return std::nullopt;
        }

        std::optional<VrFoveationLevel> ParseEnvFoveation(const char* Name)
        {
            const char* Raw = SDL_getenv(Name);
            if (!Raw || Raw[0] == '\0')
                return std::nullopt;
            const std::string Value = LowercaseCopy(Raw);
            if (Value == "off" || Value == "0" || Value == "none")
                return VrFoveationLevel::Off;
            if (Value == "low" || Value == "1")
                return VrFoveationLevel::Low;
            if (Value == "medium" || Value == "med" || Value == "2")
                return VrFoveationLevel::Medium;
            if (Value == "high" || Value == "3")
                return VrFoveationLevel::High;
            if (Value == "auto" || Value == "dynamic")
                return VrFoveationLevel::Auto;
            return std::nullopt;
        }

        std::optional<SDL_GPUSampleCount> ParseEnvMsaa(const char* Name)
        {
            const char* Raw = SDL_getenv(Name);
            if (!Raw || Raw[0] == '\0')
                return std::nullopt;
            const int Samples = SDL_atoi(Raw);
            if (Samples >= 4)
                return SDL_GPU_SAMPLECOUNT_4;
            if (Samples >= 2)
                return SDL_GPU_SAMPLECOUNT_2;
            return SDL_GPU_SAMPLECOUNT_1;
        }

        std::optional<float> ParseEnvFloat(const char* Name)
        {
            const char* Raw = SDL_getenv(Name);
            if (!Raw || Raw[0] == '\0')
                return std::nullopt;
            char* End = nullptr;
            const float Value = std::strtof(Raw, &End);
            if (End == Raw || !std::isfinite(Value) || !(Value > 0.0f))
                return std::nullopt;
            return Value;
        }

#if defined(OPENDBC_OPENXR)
        constexpr const char* KXrMetalExtension = "XR_KHR_metal_enable";
        constexpr const char* KXrVulkan2Extension = "XR_KHR_vulkan_enable2";
        constexpr const char* KXrFoveationVulkanExtension = "XR_FB_foveation_vulkan";

        XrReferenceSpaceType ReferenceType(VrTrackingSpace Mode)
        {
            switch (Mode)
            {
                case VrTrackingSpace::LocalFloor:
                    return XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR;
                case VrTrackingSpace::Stage:
                    return XR_REFERENCE_SPACE_TYPE_STAGE;
                default:
                    return XR_REFERENCE_SPACE_TYPE_LOCAL;
            }
        }

        glm::mat4 TrackingMatrix(const XrPosef& Pose)
        {
            return VrTracking::ConvertPose(
                {Pose.position.x, Pose.position.y, Pose.position.z},
                {Pose.orientation.x, Pose.orientation.y, Pose.orientation.z, Pose.orientation.w});
        }

        glm::vec4 EyeTangents(const XrFovf& Fov)
        {
            return {std::tan(Fov.angleLeft), std::tan(Fov.angleRight), std::tan(Fov.angleDown), std::tan(Fov.angleUp)};
        }

        bool LoadOpenXrLoaderLibrary()
        {
            if (const char* ExistingHint = SDL_GetHint(SDL_HINT_OPENXR_LIBRARY);
                ExistingHint && ExistingHint[0] != '\0')
            {
                return SDL_OpenXR_LoadLibrary();
            }

#if defined(_WIN32)
            constexpr auto Loader = "openxr_loader.dll";
#elif defined(__APPLE__)
            constexpr auto Loader = "libopenxr_loader.dylib";
#else
            constexpr auto Loader = "libopenxr_loader.so.1";
#endif
            if (const char* Base = SDL_GetBasePath(); Base && Base[0] != '\0')
            {
                std::error_code Error;
                const auto Bundled = dbc::PathFromUtf8(Base) / Loader;
                if (std::filesystem::is_regular_file(Bundled, Error))
                {
                    SDL_SetHint(SDL_HINT_OPENXR_LIBRARY, dbc::PathToUtf8(Bundled).c_str());
                    if (SDL_OpenXR_LoadLibrary())
                        return true;
                    SDL_ResetHint(SDL_HINT_OPENXR_LIBRARY);
                }
            }
            if (SDL_OpenXR_LoadLibrary())
            {
                return true;
            }
#if defined(__APPLE__) && !defined(SDL_PLATFORM_IOS)
            std::vector<std::string> Candidates;
            if (const char* Base = SDL_GetBasePath(); Base && Base[0] != '\0')
            {
                Candidates.push_back(std::string(Base) + "../Frameworks/libopenxr_loader.dylib");
            }
            Candidates.emplace_back("/opt/homebrew/lib/libopenxr_loader.dylib");
            Candidates.emplace_back("/usr/local/lib/libopenxr_loader.dylib");
            for (const auto& Candidate : Candidates)
            {
                std::error_code Error;
                if (!std::filesystem::is_regular_file(dbc::PathFromUtf8(Candidate), Error))
                    continue;
                SDL_SetHint(SDL_HINT_OPENXR_LIBRARY, Candidate.c_str());
                if (SDL_OpenXR_LoadLibrary())
                    return true;
                SDL_ResetHint(SDL_HINT_OPENXR_LIBRARY);
            }
#endif
            return false;
        }

        struct XrPreflightExtensions
        {
            bool GraphicsSupported = false;
            bool FoveationVulkan = false;
            bool SpaceWarp = false;
            bool PerformanceSettings = false;
            bool DisplayRefreshRate = false;
            bool LayerSettings = false;
            bool LocalFloor = false;
        };

        bool ProbeOpenXrExtensions(PFN_xrGetInstanceProcAddr GetProc, std::string_view GraphicsExtension,
                                   XrPreflightExtensions& Out, std::string& Error)
        {
            Out = {};
            if (!GetProc)
            {
                Error = "OpenXR loader did not export xrGetInstanceProcAddr";
                return false;
            }
            PFN_xrEnumerateInstanceExtensionProperties Enumerate = nullptr;
            const XrResult Lookup = GetProc(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties",
                                            reinterpret_cast<PFN_xrVoidFunction*>(&Enumerate));
            if (XR_FAILED(Lookup) || !Enumerate)
            {
                Error = "xrEnumerateInstanceExtensionProperties unavailable";
                return false;
            }
            uint32_t Count = 0;
            XrResult Result = Enumerate(nullptr, 0, &Count, nullptr);
            if (XR_FAILED(Result) || Count == 0)
            {
                Error = "OpenXR runtime returned no extensions (result " + std::to_string(Result) + ")";
                return false;
            }
            std::vector<XrExtensionProperties> Properties(Count);
            for (auto& Item : Properties)
            {
                Item.type = XR_TYPE_EXTENSION_PROPERTIES;
            }
            Result = Enumerate(nullptr, Count, &Count, Properties.data());
            if (XR_FAILED(Result))
            {
                Error = "xrEnumerateInstanceExtensionProperties failed (result " + std::to_string(Result) + ")";
                return false;
            }
            Properties.resize(std::min<std::size_t>(Count, Properties.size()));
            const auto Has = [&](std::string_view Name)
            {
                return std::any_of(Properties.begin(), Properties.end(),
                                   [&](const XrExtensionProperties& Prop) { return Prop.extensionName == Name; });
            };
            Out.GraphicsSupported = Has(GraphicsExtension);
            if (!Out.GraphicsSupported)
            {
                Error = "OpenXR runtime does not expose " + std::string(GraphicsExtension);
                return false;
            }
            Out.FoveationVulkan = GraphicsExtension == KXrVulkan2Extension && Has(XR_FB_FOVEATION_EXTENSION_NAME) &&
                                  Has(XR_FB_FOVEATION_CONFIGURATION_EXTENSION_NAME) &&
                                  Has(XR_FB_SWAPCHAIN_UPDATE_STATE_EXTENSION_NAME) && Has(KXrFoveationVulkanExtension);
            Out.SpaceWarp = Has(XR_FB_SPACE_WARP_EXTENSION_NAME);
            Out.PerformanceSettings = Has(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
            Out.DisplayRefreshRate = Has(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
            Out.LayerSettings = Has(XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME);
            Out.LocalFloor = Has(XR_EXT_LOCAL_FLOOR_EXTENSION_NAME);
            return true;
        }

        XrFoveationLevelProfileCreateInfoFB MakeNativeFoveationProfileInfo(VrFoveationLevel Level)
        {
            XrFoveationLevelProfileCreateInfoFB Info{};
            Info.type = XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB;
            Info.dynamic = XR_FOVEATION_DYNAMIC_DISABLED_FB;
            Info.verticalOffset = 0.0f;
            switch (Level)
            {
                case VrFoveationLevel::Low:
                    Info.level = XR_FOVEATION_LEVEL_LOW_FB;
                    break;
                case VrFoveationLevel::Medium:
                    Info.level = XR_FOVEATION_LEVEL_MEDIUM_FB;
                    break;
                case VrFoveationLevel::High:
                    Info.level = XR_FOVEATION_LEVEL_HIGH_FB;
                    break;
                default:
                    Info.level = XR_FOVEATION_LEVEL_NONE_FB;
                    break;
            }
            return Info;
        }
#endif
    } // namespace

    VrSystem::VrSystem(EngineKernel& Kernel) : Impl_(std::make_unique<Impl>(Kernel)) {}

    VrSystem::~VrSystem()
    {
        DetachDevice();
    }

    bool VrSystem::Configure(bool VrCapable, std::string* Error)
    {
        if (Impl_->Kernel.Gpu().GpuDevice() && VrCapable && !Impl_->Capable)
            return Invalid(Error, "VR capability must be configured before runtime initialization");
        Impl_->Disable();
        Impl_->Capable = VrCapable;
        Impl_->Tracking = {};
        Impl_->FallbackSpace = VrTrackingSpace::Local;
        Impl_->Preview = VrPreviewMode::Both;
        Impl_->WarnedUnavailable = false;
        Impl_->WarnedRecenter = false;
        Impl_->WarnedSpace = -1;
        return true;
    }

    bool VrSystem::Capable() const
    {
        return Impl_->Capable;
    }

    bool VrSystem::Supported() const
    {
        return Impl_->Supported;
    }

    bool VrSystem::Enabled() const
    {
        return Impl_->Enabled;
    }

    bool VrSystem::Pacing() const
    {
        return Impl_->Enabled && Impl_->Running;
    }

    float VrSystem::CameraHeight() const
    {
        return Impl_->Tracking.Height;
    }

    glm::mat4 VrSystem::Impl::Player() const
    {
        return glm::inverse(Kernel.Renderer().CameraView(1, 1).WorldToView);
    }

    VrPose VrSystem::HeadPose() const
    {
        return Impl_->Tracking.Compose(0, Impl_->Player());
    }

    bool VrSystem::ControllerPose(int Hand, VrPose& Pose, std::string* Error) const
    {
        if (Hand < 0 || Hand > 1)
            return Invalid(Error, "VR hand must be 0 (left) or 1 (right)");
        Pose = Impl_->Tracking.Compose(static_cast<std::size_t>(Hand + 1), Impl_->Player());
        return true;
    }

    bool VrSystem::SetCameraHeight(float Height, std::string* Error)
    {
        if (!std::isfinite(Height))
            return Invalid(Error, "VR camera height must be finite");
        Impl_->Tracking.Height = Height;
        return true;
    }

    bool VrSystem::SetPreviewMode(int Mode, std::string* Error)
    {
        if (Mode < 0 || Mode > 2)
            return Invalid(Error, "VR preview mode must be 0, 1 or 2");
        Impl_->Preview = static_cast<VrPreviewMode>(Mode);
        return true;
    }

    void VrSystem::RecenterCamera()
    {
        const bool Recentered = Impl_->Tracking.RecenterHead();
        if (Recentered)
        {
            Impl_->SpaceWarpSkipNextFrame = true;
            Impl_->SpaceWarpHistory.Invalidate();
        }
        if (!Recentered && !Impl_->WarnedRecenter)
            DBC_LOG_WARN("VR recenter requires a tracked head pose");
        Impl_->WarnedRecenter = !Recentered;
    }

    bool VrSystem::SetTrackingSpace(int Mode, std::string* Error)
    {
        if (Mode < 0 || Mode > 2)
            return Invalid(Error, "VR tracking space must be 0, 1 or 2");
        const auto Next = static_cast<VrTrackingSpace>(Mode);
        if (Next == Impl_->Tracking.Space)
            return true;
#if defined(OPENDBC_OPENXR)
        if (Impl_->Session && !Impl_->CreateSpace(Next))
        {
            if (Impl_->WarnedSpace != Mode)
                DBC_LOG_WARN("VR tracking space unchanged: {}", Impl_->Failure);
            Impl_->WarnedSpace = Mode;
            return true;
        }
#endif
        Impl_->WarnedSpace = -1;
        if (Next != VrTrackingSpace::Stage)
            Impl_->FallbackSpace = Next;
        Impl_->Tracking.Space = Next;
        Impl_->Tracking.Recenter = glm::mat4(1.0f);
        Impl_->SpaceWarpSkipNextFrame = true;
        Impl_->SpaceWarpHistory.Invalidate();
        return true;
    }

    bool VrSystem::SetEnabled(int Mode, std::string* Error)
    {
        if (Mode < 0 || Mode > 1)
            return Invalid(Error, "VR enabled mode must be 0 or 1");
        if (!Mode)
        {
            Impl_->Disable();
            return true;
        }
        if (Impl_->Enabled)
            return true;
#if defined(OPENDBC_OPENXR)
        if (Impl_->Supported)
        {
            if (Impl_->InitializeSession())
            {
                Impl_->Enabled = true;
                Impl_->WarnedUnavailable = false;
                return true;
            }
            if (!Impl_->WarnedUnavailable)
                DBC_LOG_WARN("VR activation failed: {}", Impl_->Failure);
            Impl_->WarnedUnavailable = true;
            Impl_->Disable();
            return true;
        }
#endif
        if (!Impl_->WarnedUnavailable)
            DBC_LOG_WARN("VR is unavailable; SET VR ENABLED 1 has no effect");
        Impl_->WarnedUnavailable = true;
        return true;
    }

    void VrSystem::Impl::Disable()
    {
#if defined(OPENDBC_OPENXR)
        if (Begun)
            FinishFrame(false);
        if (Device && Session && !SDL_WaitForGPUIdle(Device))
            DBC_LOG_WARN("VR GPU shutdown wait failed: {}", SDL_GetError());
#endif
        FoveationMap.Reset();
        RasterizationRateMap.Reset();
        SpaceWarpHistory.Invalidate();
        if (Device)
        {
            Kernel.Renderer().ReleaseSpaceWarpResources();
        }
        Presenter.Reset();
#if defined(OPENDBC_OPENXR)
        DestroySpaceWarpSwapchains();
        DestroyNativeFoveationProfile();
        const std::size_t ColorChainCount = LayeredColor ? 1u : 2u;
        for (std::size_t Eye = 0; Eye < ColorChainCount; ++Eye)
        {
            if (Swapchains[Eye] &&
                !Check(Calls.DestroySwapchain(Device, Swapchains[Eye], Images[Eye]), "destroy swapchain"))
                DBC_LOG_WARN("VR cleanup: {}", Failure);
        }
        Swapchains = {};
        Images = {};
        ImageCounts = {};
        LayeredColor = false;
        for (std::size_t Eye = 0; Eye < 2u; ++Eye)
        {
            if (GripSpaces[Eye])
                Calls.xrDestroySpace(GripSpaces[Eye]);
            GripSpaces[Eye] = XR_NULL_HANDLE;
        }
        if (ViewSpace)
            Calls.xrDestroySpace(ViewSpace);
        if (Space)
            Calls.xrDestroySpace(Space);
        ViewSpace = Space = XR_NULL_HANDLE;
        if (Session && !Check(Calls.xrDestroySession(Session), "destroy session"))
            DBC_LOG_WARN("VR cleanup: {}", Failure);
        Session = XR_NULL_HANDLE;
        if (ActionSet)
            Calls.xrDestroyActionSet(ActionSet);
        ActionSet = XR_NULL_HANDLE;
        Grip = XR_NULL_HANDLE;
        Acquired = {};
        Waited = {};
        Begun = false;
        SpaceChangeTime = 0;
        NativeFoveationAvailable = false;
        SpaceWarpAvailable = false;
        LayerSettingsEnabled = false;
#endif
        Enabled = Running = Focused = false;
        MultiviewRuntimeFailed = false;
        LastFrameUsedMultiview = false;
        EffectiveFoveation = VrFoveationLevel::Off;
        ActiveFoveationSource = VrFoveationSource::None;
        SpaceWarpSkipNextFrame = true;
        SpaceWarpSkipThisFrame = false;
        SpaceWarpRenderedThisFrame = false;
        CurrentRefreshRateHz = 0.0f;
        SupportedRefreshRates.clear();
        Tracking.Tracked.fill(false);
    }

    void VrSystem::DetachDevice()
    {
        if (!Impl_)
            return;
        if (Impl_->Device)
        {
            (void)Impl_->Kernel.Gpu().SavePipelineCache();
        }
        Impl_->Disable();
        Impl_->Device = nullptr;
        Impl_->Supported = false;
#if defined(OPENDBC_OPENXR)
        Impl_->Instance = XR_NULL_HANDLE;
        Impl_->System = XR_NULL_SYSTEM_ID;
        Impl_->Ext = {};
#endif
    }

    SDL_GPUDevice* VrSystem::CreateDevice()
    {
        if (!Impl_->Capable)
            return nullptr;
#if defined(OPENDBC_OPENXR)
        auto& State = *Impl_;
        if (!LoadOpenXrLoaderLibrary())
        {
            DBC_LOG_WARN("OpenXR loader unavailable; using the flat renderer: {}", SDL_GetError());
            return nullptr;
        }
        PFN_xrGetInstanceProcAddr PreflightGetProc = SDL_OpenXR_GetXrGetInstanceProcAddr();

        struct BackendCandidate
        {
            const char* Driver;
            const char* XrExtension;
            bool IsMetal;
        };
        std::vector<BackendCandidate> Candidates;
        if (const char* Forced = SDL_GetHint(SDL_HINT_GPU_DRIVER); Forced && Forced[0] != '\0')
        {
            const std::string Lower = LowercaseCopy(Forced);
            if (Lower == "metal")
                Candidates.push_back({"metal", KXrMetalExtension, true});
            else if (Lower == "vulkan")
                Candidates.push_back({"vulkan", KXrVulkan2Extension, false});
        }
        else
        {
#if defined(__APPLE__) && !defined(SDL_PLATFORM_IOS)
            // Prefer native Metal OpenXR on macOS, falling back to Vulkan/MoltenVK if the runtime exposes only Vulkan.
            Candidates.push_back({"metal", KXrMetalExtension, true});
#endif
            Candidates.push_back({"vulkan", KXrVulkan2Extension, false});
        }

        struct CandidateProbe
        {
            BackendCandidate Backend;
            XrPreflightExtensions Exts;
        };
        std::vector<CandidateProbe> ReadyCandidates;
        std::string LastProbeError;
        for (const auto& Candidate : Candidates)
        {
            XrPreflightExtensions Probed{};
            std::string ProbeError;
            if (ProbeOpenXrExtensions(PreflightGetProc, Candidate.XrExtension, Probed, ProbeError))
            {
                ReadyCandidates.push_back({Candidate, Probed});
            }
            else
            {
                LastProbeError = std::move(ProbeError);
            }
        }
        // Release our preflight refcount before SDL_CreateGPUDeviceWithProperties opens its own.
        SDL_OpenXR_UnloadLibrary();

        if (ReadyCandidates.empty())
        {
            DBC_LOG_WARN("OpenXR preflight found no compatible graphics backend; using the flat renderer: {}",
                         LastProbeError);
            return nullptr;
        }

#ifdef NDEBUG
        constexpr bool GpuDebugMode = false;
#else
        constexpr bool GpuDebugMode = true;
#endif

        for (const auto& Candidate : ReadyCandidates)
        {
            const std::vector<std::byte> PipelineCache =
                !Candidate.Backend.IsMetal ? GraphicsDeviceSystem::LoadPipelineCacheData() : std::vector<std::byte>{};
            const SDL_PropertiesID Props = SDL_CreateProperties();
            if (!Props)
                continue;

            const bool BaseConfigured =
                GraphicsDeviceSystem::ConfigureDeviceProperties(Props, Candidate.Backend.Driver, GpuDebugMode,
                                                                PipelineCache) &&
                SDL_SetBooleanProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_FOVEATION_BOOLEAN, true) &&
                SDL_SetBooleanProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_XR_ENABLE_BOOLEAN, true) &&
                SDL_SetPointerProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_XR_INSTANCE_POINTER, &State.Instance) &&
                SDL_SetPointerProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_XR_SYSTEM_ID_POINTER, &State.System) &&
                SDL_SetNumberProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_XR_VERSION_NUMBER, XR_MAKE_VERSION(1, 1, 0)) &&
                SDL_SetNumberProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_XR_FORM_FACTOR_NUMBER,
                                      XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY) &&
                SDL_SetStringProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_XR_APPLICATION_NAME_STRING, "OpenDBC") &&
                SDL_SetStringProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_XR_ENGINE_NAME_STRING, "OpenDBC");

            SDL_GPUDevice* Device = nullptr;
            VrSystem::Impl::Extensions ActiveExt{};
            if (BaseConfigured)
            {
                const auto AttemptCreate = [&](bool LocalFloor, bool FoveationVulkan, bool PerfSettings,
                                               bool LayerSettings, bool SpaceWarp, bool RefreshRate)
                {
                    if (Device)
                        return;
                    std::array<const char*, 12> ExtNames{};
                    std::size_t Count = 0;
                    if (FoveationVulkan)
                    {
                        ExtNames[Count++] = XR_FB_FOVEATION_EXTENSION_NAME;
                        ExtNames[Count++] = XR_FB_FOVEATION_CONFIGURATION_EXTENSION_NAME;
                        ExtNames[Count++] = XR_FB_SWAPCHAIN_UPDATE_STATE_EXTENSION_NAME;
                        ExtNames[Count++] = KXrFoveationVulkanExtension;
                    }
                    if (SpaceWarp)
                        ExtNames[Count++] = XR_FB_SPACE_WARP_EXTENSION_NAME;
                    if (PerfSettings)
                        ExtNames[Count++] = XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME;
                    if (LayerSettings)
                        ExtNames[Count++] = XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME;
                    if (RefreshRate)
                        ExtNames[Count++] = XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME;
                    if (LocalFloor)
                        ExtNames[Count++] = XR_EXT_LOCAL_FLOOR_EXTENSION_NAME;

                    State.Instance = XR_NULL_HANDLE;
                    State.System = XR_NULL_SYSTEM_ID;
                    if (!SDL_SetNumberProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_XR_EXTENSION_COUNT_NUMBER,
                                               static_cast<Sint64>(Count)) ||
                        !SDL_SetPointerProperty(Props, SDL_PROP_GPU_DEVICE_CREATE_XR_EXTENSION_NAMES_POINTER,
                                                Count ? ExtNames.data() : nullptr))
                    {
                        return;
                    }
                    Device = SDL_CreateGPUDeviceWithProperties(Props);
                    if (Device)
                    {
                        ActiveExt = {};
                        ActiveExt.Metal = Candidate.Backend.IsMetal;
                        ActiveExt.Vulkan = !Candidate.Backend.IsMetal;
                        ActiveExt.LocalFloor = LocalFloor;
                        ActiveExt.FoveationVulkan = FoveationVulkan;
                        ActiveExt.PerformanceSettings = PerfSettings;
                        ActiveExt.LayerSettings = LayerSettings;
                        ActiveExt.SpaceWarp = SpaceWarp;
                        ActiveExt.DisplayRefreshRate = RefreshRate;
                    }
                };

                const auto& P = Candidate.Exts;
                AttemptCreate(P.LocalFloor, P.FoveationVulkan, P.PerformanceSettings, P.LayerSettings, P.SpaceWarp,
                              P.DisplayRefreshRate);
                if (!Device && P.LocalFloor)
                    AttemptCreate(false, P.FoveationVulkan, P.PerformanceSettings, P.LayerSettings, P.SpaceWarp,
                                  P.DisplayRefreshRate);
                if (!Device && P.FoveationVulkan)
                    AttemptCreate(false, false, P.PerformanceSettings, P.LayerSettings, P.SpaceWarp,
                                  P.DisplayRefreshRate);
                if (!Device && P.PerformanceSettings)
                    AttemptCreate(false, false, false, P.LayerSettings, P.SpaceWarp, P.DisplayRefreshRate);
                if (!Device && P.LayerSettings)
                    AttemptCreate(false, false, false, false, P.SpaceWarp, P.DisplayRefreshRate);
                if (!Device && P.SpaceWarp)
                    AttemptCreate(false, false, false, false, false, P.DisplayRefreshRate);
                if (!Device && P.DisplayRefreshRate)
                    AttemptCreate(false, false, false, false, false, false);
            }
            SDL_DestroyProperties(Props);

            if (!Device)
            {
                DBC_LOG_WARN("OpenXR {} device creation failed: {}", Candidate.Backend.Driver, SDL_GetError());
                continue;
            }

            auto GetProc = SDL_OpenXR_GetXrGetInstanceProcAddr();
            bool Loaded = GetProc && State.Instance && State.System;
#define DBC_XR_LOAD(Name)                                                                                              \
    if (Loaded &&                                                                                                      \
        (!State.Check(GetProc(State.Instance, #Name, reinterpret_cast<PFN_xrVoidFunction*>(&State.Calls.Name)),        \
                      #Name) ||                                                                                        \
         !State.Calls.Name))                                                                                           \
        Loaded = false;
            DBC_XR_FUNCTIONS(DBC_XR_LOAD)
#undef DBC_XR_LOAD

            const auto LoadOptional = [&](const char* Name, auto& Fn)
            {
                Fn = nullptr;
                if (GetProc && State.Instance)
                {
                    if (XR_FAILED(GetProc(State.Instance, Name, reinterpret_cast<PFN_xrVoidFunction*>(&Fn))))
                        Fn = nullptr;
                }
            };
            if (Loaded)
            {
                if (ActiveExt.PerformanceSettings)
                    LoadOptional("xrPerfSettingsSetPerformanceLevelEXT",
                                 State.Calls.xrPerfSettingsSetPerformanceLevelEXT);
                if (ActiveExt.DisplayRefreshRate)
                {
                    LoadOptional("xrEnumerateDisplayRefreshRatesFB", State.Calls.xrEnumerateDisplayRefreshRatesFB);
                    LoadOptional("xrGetDisplayRefreshRateFB", State.Calls.xrGetDisplayRefreshRateFB);
                    LoadOptional("xrRequestDisplayRefreshRateFB", State.Calls.xrRequestDisplayRefreshRateFB);
                }
                if (ActiveExt.FoveationVulkan)
                {
                    LoadOptional("xrCreateFoveationProfileFB", State.Calls.xrCreateFoveationProfileFB);
                    LoadOptional("xrDestroyFoveationProfileFB", State.Calls.xrDestroyFoveationProfileFB);
                    LoadOptional("xrUpdateSwapchainFB", State.Calls.xrUpdateSwapchainFB);
                }
            }

            uint32_t Count = 0;
            if (Loaded &&
                State.Check(State.Calls.xrEnumerateViewConfigurationViews(State.Instance, State.System,
                                                                          XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0,
                                                                          &Count, nullptr),
                            "enumerate stereo views") &&
                Count == 2)
            {
                State.Device = Device;
                State.Supported = true;
                State.Ext = ActiveExt;
                DBC_LOG_INFO("OpenXR {} backend initialized (foveation_vk={}, space_warp={}, perf={}, refresh={}, "
                             "sharpen={})",
                             Candidate.Backend.Driver, ActiveExt.FoveationVulkan, ActiveExt.SpaceWarp,
                             ActiveExt.PerformanceSettings, ActiveExt.DisplayRefreshRate, ActiveExt.LayerSettings);
                return Device;
            }
            SDL_DestroyGPUDevice(Device);
        }

        State.Instance = XR_NULL_HANDLE;
        State.System = XR_NULL_SYSTEM_ID;
        State.Ext = {};
        DBC_LOG_WARN("OpenXR initialization failed; using the flat renderer: {} {}", SDL_GetError(), State.Failure);
#else
        DBC_LOG_WARN("OpenXR is unavailable on this build; using the flat renderer");
#endif
        return nullptr;
    }

#if defined(OPENDBC_OPENXR)
    void VrSystem::Impl::ApplyEnvOverrides()
    {
        if (OverridesApplied)
            return;
        OverridesApplied = true;
        if (const auto Multiview = ParseEnvBool("OPENDBC_VR_MULTIVIEW"))
            MultiviewRequested = *Multiview;
        if (const auto Foveation = ParseEnvFoveation("OPENDBC_VR_FOVEATION"))
            FoveationSetting = *Foveation;
        if (const auto SpaceWarp = ParseEnvBool("OPENDBC_VR_SPACEWARP"))
            SpaceWarpRequested = *SpaceWarp;
        if (const auto Msaa = ParseEnvMsaa("OPENDBC_VR_MSAA"))
            RequestedMsaa = *Msaa;
        if (const auto Refresh = ParseEnvFloat("OPENDBC_VR_REFRESH_RATE"))
            PreferredRefreshRateHz = *Refresh;
    }

    bool VrSystem::Impl::Check(XrResult Result, const char* Operation)
    {
        if (XR_SUCCEEDED(Result))
            return true;
        if (Result == XR_ERROR_INSTANCE_LOST)
            Supported = false;
        Failure = std::string(Operation) + " failed (OpenXR " + std::to_string(Result) + ")";
        return false;
    }

    void VrSystem::Impl::DestroyNativeFoveationProfile()
    {
        if (FoveationProfile != XR_NULL_HANDLE && Calls.xrDestroyFoveationProfileFB)
        {
            (void)Calls.xrDestroyFoveationProfileFB(FoveationProfile);
        }
        FoveationProfile = XR_NULL_HANDLE;
        FoveationProfileApplied = false;
        AppliedNativeFoveation = VrFoveationLevel::Off;
    }

    bool VrSystem::Impl::SyncNativeFoveationProfile(VrFoveationLevel Level)
    {
        if (!NativeFoveationAvailable || !Session || !Calls.xrCreateFoveationProfileFB ||
            !Calls.xrDestroyFoveationProfileFB || !Calls.xrUpdateSwapchainFB || !Swapchains[0])
            return false;
        const VrFoveationLevel StaticLevel =
            ValidStaticVrFoveationLevel(Level) ? Level : VrFoveationLevel::Off;
        if (FoveationProfileApplied && AppliedNativeFoveation == StaticLevel)
            return true;

        XrFoveationLevelProfileCreateInfoFB LevelInfo = MakeNativeFoveationProfileInfo(StaticLevel);
        XrFoveationProfileCreateInfoFB ProfileInfo{};
        ProfileInfo.type = XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB;
        ProfileInfo.next = &LevelInfo;
        XrFoveationProfileFB NewProfile = XR_NULL_HANDLE;
        if (XR_FAILED(Calls.xrCreateFoveationProfileFB(Session, &ProfileInfo, &NewProfile)) ||
            NewProfile == XR_NULL_HANDLE)
        {
            NativeFoveationAvailable = false;
            DestroyNativeFoveationProfile();
            return false;
        }

        XrSwapchainStateFoveationFB SwapchainState{};
        SwapchainState.type = XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB;
        SwapchainState.profile = NewProfile;
        const auto* BaseState = reinterpret_cast<const XrSwapchainStateBaseHeaderFB*>(&SwapchainState);
        XrResult Updated = Calls.xrUpdateSwapchainFB(Swapchains[0], BaseState);
        if (XR_SUCCEEDED(Updated) && !LayeredColor && Swapchains[1])
            Updated = Calls.xrUpdateSwapchainFB(Swapchains[1], BaseState);
        if (XR_FAILED(Updated))
        {
            Calls.xrDestroyFoveationProfileFB(NewProfile);
            NativeFoveationAvailable = false;
            DestroyNativeFoveationProfile();
            return false;
        }

        if (FoveationProfile != XR_NULL_HANDLE)
            Calls.xrDestroyFoveationProfileFB(FoveationProfile);
        FoveationProfile = NewProfile;
        AppliedNativeFoveation = StaticLevel;
        FoveationProfileApplied = true;
        return true;
    }

    void VrSystem::Impl::ApplyPerformanceSettings(const char* Reason)
    {
        if (!Ext.PerformanceSettings || !Calls.xrPerfSettingsSetPerformanceLevelEXT || !Session)
            return;
        const XrResult CpuRes = Calls.xrPerfSettingsSetPerformanceLevelEXT(Session, XR_PERF_SETTINGS_DOMAIN_CPU_EXT,
                                                                           XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
        XrResult GpuRes = Calls.xrPerfSettingsSetPerformanceLevelEXT(Session, XR_PERF_SETTINGS_DOMAIN_GPU_EXT,
                                                                     XR_PERF_SETTINGS_LEVEL_BOOST_EXT);
        if (XR_FAILED(GpuRes))
        {
            GpuRes = Calls.xrPerfSettingsSetPerformanceLevelEXT(Session, XR_PERF_SETTINGS_DOMAIN_GPU_EXT,
                                                                XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
        }
        if (XR_FAILED(CpuRes) || XR_FAILED(GpuRes))
        {
            DBC_LOG_WARN("OpenXR performance settings [{}] returned cpu={} gpu={}", Reason, static_cast<int>(CpuRes),
                         static_cast<int>(GpuRes));
        }
    }

    void VrSystem::Impl::InitializeRefreshRates()
    {
        SupportedRefreshRates.clear();
        CurrentRefreshRateHz = 0.0f;
        if (!Ext.DisplayRefreshRate || !Session || !Calls.xrEnumerateDisplayRefreshRatesFB)
            return;
        uint32_t Count = 0;
        if (XR_SUCCEEDED(Calls.xrEnumerateDisplayRefreshRatesFB(Session, 0, &Count, nullptr)) && Count > 0)
        {
            SupportedRefreshRates.resize(Count);
            if (XR_SUCCEEDED(Calls.xrEnumerateDisplayRefreshRatesFB(Session, Count, &Count,
                                                                    SupportedRefreshRates.data())))
            {
                SupportedRefreshRates.resize(Count);
                std::sort(SupportedRefreshRates.begin(), SupportedRefreshRates.end());
            }
            else
            {
                SupportedRefreshRates.clear();
            }
        }
        if (Calls.xrGetDisplayRefreshRateFB)
        {
            float Rate = 0.0f;
            if (XR_SUCCEEDED(Calls.xrGetDisplayRefreshRateFB(Session, &Rate)) && std::isfinite(Rate) && Rate > 0.0f)
                CurrentRefreshRateHz = Rate;
        }
    }

    void VrSystem::Impl::RequestPreferredRefreshRate()
    {
        if (!Ext.DisplayRefreshRate || !Session || !Calls.xrRequestDisplayRefreshRateFB ||
            !(PreferredRefreshRateHz > 0.0f) || SupportedRefreshRates.empty())
            return;
        float Best = SupportedRefreshRates.front();
        float BestDiff = std::abs(Best - PreferredRefreshRateHz);
        for (const float Rate : SupportedRefreshRates)
        {
            const float Diff = std::abs(Rate - PreferredRefreshRateHz);
            if (Diff < BestDiff)
            {
                Best = Rate;
                BestDiff = Diff;
            }
        }
        const XrResult Res = Calls.xrRequestDisplayRefreshRateFB(Session, Best);
        if (XR_FAILED(Res))
        {
            DBC_LOG_WARN("OpenXR xrRequestDisplayRefreshRateFB({:.1f} Hz) failed ({})", Best, static_cast<int>(Res));
        }
    }

    void VrSystem::Impl::ConfigureSpaceWarp(std::span<const SDL_GPUTextureFormat> Formats)
    {
        SpaceWarpAvailable = false;
        SpaceWarpWidth = SpaceWarpHeight = 0;
        SpaceWarpDepthFormat = SDL_GPU_TEXTUREFORMAT_INVALID;
        if (!Ext.SpaceWarp || !SpaceWarpRequested || !LayeredColor || !Device || !Kernel.Gpu().SupportsMultiview())
            return;
        XrSystemSpaceWarpPropertiesFB WarpProps{};
        WarpProps.type = XR_TYPE_SYSTEM_SPACE_WARP_PROPERTIES_FB;
        XrSystemProperties SysProps{};
        SysProps.type = XR_TYPE_SYSTEM_PROPERTIES;
        SysProps.next = &WarpProps;
        if (XR_FAILED(Calls.xrGetSystemProperties(Instance, System, &SysProps)))
            return;
        const Uint32 W = WarpProps.recommendedMotionVectorImageRectWidth;
        const Uint32 H = WarpProps.recommendedMotionVectorImageRectHeight;
        constexpr auto MaxExtent = static_cast<Uint32>(std::numeric_limits<int32_t>::max());
        if (!W || !H || W > MaxExtent || H > MaxExtent)
            return;
        const auto Supports = [&](SDL_GPUTextureFormat Candidate, SDL_GPUTextureUsageFlags Usage)
        {
            return std::find(Formats.begin(), Formats.end(), Candidate) != Formats.end() &&
                   SDL_GPUTextureSupportsFormat(Device, Candidate, SDL_GPU_TEXTURETYPE_2D_ARRAY, Usage);
        };
        if (!Supports(SpaceWarpMotionFormat, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET))
            return;
        for (const auto Candidate :
             {SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT, SDL_GPU_TEXTUREFORMAT_D32_FLOAT,
              SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT, SDL_GPU_TEXTUREFORMAT_D16_UNORM})
        {
            if (Supports(Candidate, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET))
            {
                SpaceWarpDepthFormat = Candidate;
                SpaceWarpWidth = W;
                SpaceWarpHeight = H;
                SpaceWarpAvailable = true;
                DBC_LOG_INFO("OpenXR SpaceWarp ready ({}x{}, depth format {})", W, H, static_cast<int>(Candidate));
                return;
            }
        }
    }

    void VrSystem::Impl::PrepareSpaceWarpSwapchains()
    {
        if (!SpaceWarpRequested || !SpaceWarpAvailable || !Running || SpaceWarpMotionSwapchain != XR_NULL_HANDLE)
            return;
        const auto CreateLayerChain = [&](XrSwapchain& Chain, SDL_GPUTexture**& ChainImages, Uint32& ChainCount,
                                          SDL_GPUTextureFormat ChainFormat, XrSwapchainUsageFlags Usage)
        {
            XrSwapchainCreateInfo Info{};
            Info.type = XR_TYPE_SWAPCHAIN_CREATE_INFO;
            Info.usageFlags = Usage;
            Info.width = SpaceWarpWidth;
            Info.height = SpaceWarpHeight;
            Info.sampleCount = Info.faceCount = Info.mipCount = 1;
            Info.arraySize = 2;
            const XrResult Created =
                Calls.CreateSwapchain(Device, Session, &Info, ChainFormat, &Chain, &ChainImages);
            if (XR_FAILED(Created) || !Chain || !ChainImages)
                return false;
            if (XR_FAILED(Calls.xrEnumerateSwapchainImages(Chain, 0, &ChainCount, nullptr)) || ChainCount == 0)
                return false;
            return true;
        };
        if (!CreateLayerChain(SpaceWarpMotionSwapchain, SpaceWarpMotionImages, SpaceWarpMotionImageCount,
                              SpaceWarpMotionFormat,
                              XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT) ||
            !CreateLayerChain(SpaceWarpDepthSwapchain, SpaceWarpDepthImages, SpaceWarpDepthImageCount,
                              SpaceWarpDepthFormat,
                              XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT))
        {
            DBC_LOG_WARN("Cannot create OpenXR SpaceWarp swapchains; disabling SpaceWarp");
            DestroySpaceWarpSwapchains();
            SpaceWarpAvailable = false;
        }
    }

    void VrSystem::Impl::DestroySpaceWarpSwapchains()
    {
        if (SpaceWarpDepthSwapchain != XR_NULL_HANDLE)
        {
            (void)Calls.DestroySwapchain(Device, SpaceWarpDepthSwapchain, SpaceWarpDepthImages);
        }
        if (SpaceWarpMotionSwapchain != XR_NULL_HANDLE)
        {
            (void)Calls.DestroySwapchain(Device, SpaceWarpMotionSwapchain, SpaceWarpMotionImages);
        }
        SpaceWarpMotionSwapchain = XR_NULL_HANDLE;
        SpaceWarpMotionImages = nullptr;
        SpaceWarpMotionImageCount = 0;
        SpaceWarpMotionAcquired = SpaceWarpMotionWaited = false;
        SpaceWarpDepthSwapchain = XR_NULL_HANDLE;
        SpaceWarpDepthImages = nullptr;
        SpaceWarpDepthImageCount = 0;
        SpaceWarpDepthAcquired = SpaceWarpDepthWaited = false;
    }

    bool VrSystem::Impl::CreateSpace(VrTrackingSpace Mode)
    {
        uint32_t Count = 0;
        if (!Check(Calls.xrEnumerateReferenceSpaces(Session, 0, &Count, nullptr), "enumerate reference spaces"))
            return false;
        std::vector<XrReferenceSpaceType> Spaces(Count);
        if (!Check(Calls.xrEnumerateReferenceSpaces(Session, Count, &Count, Spaces.data()),
                   "enumerate reference spaces"))
            return false;
        if (std::find(Spaces.begin(), Spaces.end(), ReferenceType(Mode)) == Spaces.end())
        {
            Failure = "requested reference space is unavailable";
            return false;
        }
        XrReferenceSpaceCreateInfo Info{};
        Info.type = XR_TYPE_REFERENCE_SPACE_CREATE_INFO;
        Info.referenceSpaceType = ReferenceType(Mode);
        Info.poseInReferenceSpace.orientation.w = 1;
        XrSpace Next = XR_NULL_HANDLE;
        if (!Check(Calls.xrCreateReferenceSpace(Session, &Info, &Next), "create reference space"))
            return false;
        if (Space)
            Calls.xrDestroySpace(Space);
        Space = Next;
        Tracking.Space = Mode;
        Tracking.Recenter = glm::mat4(1.0f);
        Tracking.Tracked.fill(false);
        // Cached poses must not be reinterpreted in a different reference frame.
        Tracking.Valid.fill(false);
        SpaceWarpSkipNextFrame = true;
        SpaceWarpHistory.Invalidate();
        return true;
    }

    bool VrSystem::Impl::CreateActions()
    {
        XrActionSetCreateInfo Set{};
        Set.type = XR_TYPE_ACTION_SET_CREATE_INFO;
        SDL_strlcpy(Set.actionSetName, "opendbc_grip", sizeof(Set.actionSetName));
        SDL_strlcpy(Set.localizedActionSetName, "OpenDBC controllers", sizeof(Set.localizedActionSetName));
        if (!Check(Calls.xrCreateActionSet(Instance, &Set, &ActionSet), "create action set"))
            return false;
        for (std::size_t Hand = 0; Hand < 2; ++Hand)
            if (!Check(Calls.xrStringToPath(Instance, Hand == 0 ? "/user/hand/left" : "/user/hand/right", &Hands[Hand]),
                       "hand path"))
                return false;
        XrActionCreateInfo Action{};
        Action.type = XR_TYPE_ACTION_CREATE_INFO;
        Action.actionType = XR_ACTION_TYPE_POSE_INPUT;
        SDL_strlcpy(Action.actionName, "grip_pose", sizeof(Action.actionName));
        SDL_strlcpy(Action.localizedActionName, "Grip pose", sizeof(Action.localizedActionName));
        Action.countSubactionPaths = 2;
        Action.subactionPaths = Hands.data();
        if (!Check(Calls.xrCreateAction(ActionSet, &Action, &Grip), "create grip action"))
            return false;
        std::array<XrActionSuggestedBinding, 2> Bindings{};
        for (std::size_t Hand = 0; Hand < 2; ++Hand)
        {
            Bindings[Hand].action = Grip;
            if (!Check(Calls.xrStringToPath(
                           Instance, Hand == 0 ? "/user/hand/left/input/grip/pose" : "/user/hand/right/input/grip/pose",
                           &Bindings[Hand].binding),
                       "grip path"))
                return false;
        }
        for (const char* Profile :
             {"/interaction_profiles/khr/simple_controller", "/interaction_profiles/oculus/touch_controller",
              "/interaction_profiles/valve/index_controller", "/interaction_profiles/htc/vive_controller",
              "/interaction_profiles/microsoft/motion_controller"})
        {
            XrInteractionProfileSuggestedBinding Suggest{};
            Suggest.type = XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING;
            if (!Check(Calls.xrStringToPath(Instance, Profile, &Suggest.interactionProfile),
                       "interaction profile path"))
                return false;
            Suggest.countSuggestedBindings = 2;
            Suggest.suggestedBindings = Bindings.data();
            const auto Result = Calls.xrSuggestInteractionProfileBindings(Instance, &Suggest);
            if (Result != XR_ERROR_PATH_UNSUPPORTED && !Check(Result, "suggest grip bindings"))
                return false;
        }
        XrSessionActionSetsAttachInfo Attach{};
        Attach.type = XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO;
        Attach.countActionSets = 1;
        Attach.actionSets = &ActionSet;
        if (!Check(Calls.xrAttachSessionActionSets(Session, &Attach), "attach action set"))
            return false;
        for (std::size_t Hand = 0; Hand < 2; ++Hand)
        {
            XrActionSpaceCreateInfo Info{};
            Info.type = XR_TYPE_ACTION_SPACE_CREATE_INFO;
            Info.action = Grip;
            Info.subactionPath = Hands[Hand];
            Info.poseInActionSpace.orientation.w = 1;
            if (!Check(Calls.xrCreateActionSpace(Session, &Info, &GripSpaces[Hand]), "create grip space"))
                return false;
        }
        return true;
    }

    bool VrSystem::Impl::InitializeSession()
    {
        Failure.clear();
        ApplyEnvOverrides();
        MultiviewRuntimeFailed = false;
        LastFrameUsedMultiview = false;
        SpaceWarpHistory.Invalidate();
        SpaceWarpSkipNextFrame = true;
        LayerSettingsEnabled = Ext.LayerSettings;

        XrSessionCreateInfo Create{};
        Create.type = XR_TYPE_SESSION_CREATE_INFO;
        if (!Check(Calls.CreateSession(Device, &Create, &Session), "create session"))
            return false;
        InitializeRefreshRates();

        uint32_t Count = 0;
        for (auto& Config : Configs)
            Config = {XR_TYPE_VIEW_CONFIGURATION_VIEW, nullptr, 0, 0, 0, 0, 0, 0};
        if (!Check(Calls.xrEnumerateViewConfigurationViews(Instance, System, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                                           2, &Count, Configs.data()),
                   "enumerate stereo configuration") ||
            Count != 2)
            return false;
        if (!Check(Calls.xrEnumerateEnvironmentBlendModes(Instance, System, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                                          0, &Count, nullptr),
                   "enumerate blend modes"))
            return false;
        std::vector<XrEnvironmentBlendMode> Modes(Count);
        if (!Check(Calls.xrEnumerateEnvironmentBlendModes(Instance, System, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                                          Count, &Count, Modes.data()),
                   "enumerate blend modes"))
            return false;
        if (std::find(Modes.begin(), Modes.end(), XR_ENVIRONMENT_BLEND_MODE_OPAQUE) == Modes.end())
        {
            Failure = "VR requires an opaque stereo environment";
            return false;
        }

        int FormatCount = 0;
        auto* Formats = Calls.Formats(Device, Session, &FormatCount);
        std::vector<SDL_GPUTextureFormat> FormatList;
        Format = SDL_GPU_TEXTUREFORMAT_INVALID;
        if (Formats)
        {
            if (FormatCount > 0)
                FormatList.assign(Formats, Formats + FormatCount);
            for (auto Preferred : {SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB,
                                   SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM})
                if (std::find(FormatList.begin(), FormatList.end(), Preferred) != FormatList.end())
                {
                    Format = Preferred;
                    break;
                }
            SDL_free(Formats);
        }
        if (Format == SDL_GPU_TEXTUREFORMAT_INVALID)
        {
            Failure = "no compatible XR color format";
            return false;
        }

        for (std::size_t Eye = 0; Eye < 2; ++Eye)
        {
            const uint32_t W = Configs[Eye].recommendedImageRectWidth;
            const uint32_t H = Configs[Eye].recommendedImageRectHeight;
            if (!W || !H || W > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
                H > static_cast<uint32_t>(std::numeric_limits<int>::max()))
            {
                Failure = "invalid XR eye dimensions";
                return false;
            }
        }

        bool WantNativeFoveation = false;
        if (Ext.FoveationVulkan && Device && Calls.xrCreateFoveationProfileFB && Calls.xrDestroyFoveationProfileFB &&
            Calls.xrUpdateSwapchainFB && Calls.GetSwapchainFoveationTexture)
        {
            const auto& FovCaps = Kernel.Gpu().Capabilities().Foveation;
            WantNativeFoveation = Kernel.Gpu().Capabilities().FoveationSupported &&
                                  FovCaps.method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP;
        }

        XrSwapchainCreateInfoFoveationFB FoveationCreate{};
        FoveationCreate.type = XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB;
        FoveationCreate.flags = XR_SWAPCHAIN_CREATE_FOVEATION_FRAGMENT_DENSITY_MAP_BIT_FB;

        const auto CreateColorSwapchain = [&](std::size_t Slot, uint32_t Width, uint32_t Height, uint32_t ArraySize,
                                              bool& OutCopySource, bool& OutNativeFoveation) -> XrResult
        {
            XrSwapchainCreateInfo Info{};
            Info.type = XR_TYPE_SWAPCHAIN_CREATE_INFO;
            Info.width = Width;
            Info.height = Height;
            Info.sampleCount = Info.faceCount = Info.mipCount = 1;
            Info.arraySize = ArraySize;

            OutCopySource = true;
            OutNativeFoveation = false;
            const auto Try = [&](XrSwapchainUsageFlags Usage, const void* Next)
            {
                Info.usageFlags = Usage;
                Info.next = Next;
                return Calls.CreateSwapchain(Device, Session, &Info, Format, &Swapchains[Slot], &Images[Slot]);
            };

            XrResult Result = XR_ERROR_FEATURE_UNSUPPORTED;
            if (WantNativeFoveation)
            {
                Result = Try(XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT,
                             &FoveationCreate);
                if (XR_FAILED(Result))
                {
                    OutCopySource = false;
                    Result = Try(XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT, &FoveationCreate);
                }
                if (XR_SUCCEEDED(Result))
                {
                    OutNativeFoveation =
                        Device && Images[Slot] && Images[Slot][0] && Calls.GetSwapchainFoveationTexture &&
                        Calls.GetSwapchainFoveationTexture(Device, Images[Slot][0]) != nullptr;
                    return Result;
                }
                WantNativeFoveation = false;
                OutCopySource = true;
            }
            Result = Try(XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT, nullptr);
            if (XR_FAILED(Result))
            {
                OutCopySource = false;
                Result = Try(XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT, nullptr);
            }
            return Result;
        };

        LayeredColor = false;
        NativeFoveationAvailable = false;
        CopySource = true;
        const bool CanTryLayered =
            MultiviewRequested && Device && Kernel.Gpu().SupportsMultiview() &&
            Configs[0].recommendedImageRectWidth == Configs[1].recommendedImageRectWidth &&
            Configs[0].recommendedImageRectHeight == Configs[1].recommendedImageRectHeight &&
            SDL_GPUTextureSupportsFormat(Device, Format, SDL_GPU_TEXTURETYPE_2D_ARRAY,
                                         SDL_GPU_TEXTUREUSAGE_COLOR_TARGET);
        if (CanTryLayered)
        {
            bool LayeredCopySource = true;
            bool LayeredNativeFov = false;
            const XrResult LayeredRes =
                CreateColorSwapchain(0, Configs[0].recommendedImageRectWidth, Configs[0].recommendedImageRectHeight, 2u,
                                     LayeredCopySource, LayeredNativeFov);
            if (XR_SUCCEEDED(LayeredRes) &&
                XR_SUCCEEDED(Calls.xrEnumerateSwapchainImages(Swapchains[0], 0, &ImageCounts[0], nullptr)) &&
                ImageCounts[0] > 0)
            {
                LayeredColor = true;
                CopySource = LayeredCopySource;
                NativeFoveationAvailable = LayeredNativeFov;
            }
            else
            {
                if (Swapchains[0])
                    (void)Calls.DestroySwapchain(Device, Swapchains[0], Images[0]);
                Swapchains[0] = XR_NULL_HANDLE;
                Images[0] = nullptr;
                ImageCounts[0] = 0;
            }
        }

        if (!LayeredColor)
        {
            bool AllCopySource = true;
            bool AllNativeFov = true;
            for (std::size_t Eye = 0; Eye < 2; ++Eye)
            {
                bool EyeCopySource = true;
                bool EyeNativeFov = false;
                const XrResult Result = CreateColorSwapchain(Eye, Configs[Eye].recommendedImageRectWidth,
                                                             Configs[Eye].recommendedImageRectHeight, 1u, EyeCopySource,
                                                             EyeNativeFov);
                if (!Check(Result, "create eye swapchain"))
                    return false;
                if (!Check(Calls.xrEnumerateSwapchainImages(Swapchains[Eye], 0, &ImageCounts[Eye], nullptr),
                           "count eye images") ||
                    !ImageCounts[Eye])
                    return false;
                AllCopySource &= EyeCopySource;
                AllNativeFov &= EyeNativeFov;
            }
            CopySource = AllCopySource;
            NativeFoveationAvailable = AllNativeFov;
        }

        ConfigureSpaceWarp(FormatList);

        const bool DeviceFoveation = Device && Kernel.Gpu().Capabilities().FoveationSupported;
        if (FoveationSetting == VrFoveationLevel::Auto)
        {
            DynamicFoveation.Configure(DeviceFoveation, VrFoveationLevel::High);
        }
        else
        {
            DynamicFoveation.Configure(false, FoveationSetting);
        }

        const auto RequestedSpace = Tracking.Space;
        if (!CreateSpace(RequestedSpace))
        {
            if (RequestedSpace != VrTrackingSpace::Stage)
                return false;
            DBC_LOG_WARN("STAGE unavailable; retaining the previous tracking space");
            if (!CreateSpace(FallbackSpace))
                return false;
        }
        XrReferenceSpaceCreateInfo ViewInfo{};
        ViewInfo.type = XR_TYPE_REFERENCE_SPACE_CREATE_INFO;
        ViewInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        ViewInfo.poseInReferenceSpace.orientation.w = 1;
        if (!Check(Calls.xrCreateReferenceSpace(Session, &ViewInfo, &ViewSpace), "create VIEW space"))
            return false;
        return CreateActions();
    }

    bool VrSystem::Impl::PollEvents()
    {
        XrEventDataBuffer Event{};
        Event.type = XR_TYPE_EVENT_DATA_BUFFER;
        for (;;)
        {
            const auto Result = Calls.xrPollEvent(Instance, &Event);
            if (Result == XR_EVENT_UNAVAILABLE)
                return true;
            if (!Check(Result, "poll events"))
                return false;
            if (Event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING)
            {
                Failure = "OpenXR instance lost";
                Supported = false;
                return false;
            }
            if (Event.type == XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB)
            {
                const auto& Change = reinterpret_cast<const XrEventDataDisplayRefreshRateChangedFB&>(Event);
                if (std::isfinite(Change.toDisplayRefreshRate) && Change.toDisplayRefreshRate > 0.0f)
                    CurrentRefreshRateHz = Change.toDisplayRefreshRate;
            }
            if (Event.type == XR_TYPE_EVENT_DATA_PERF_SETTINGS_EXT)
            {
                const auto& Perf = reinterpret_cast<const XrEventDataPerfSettingsEXT&>(Event);
                DBC_LOG_INFO("OpenXR performance notification: domain={} subDomain={} level {} -> {}",
                             static_cast<int>(Perf.domain), static_cast<int>(Perf.subDomain),
                             static_cast<int>(Perf.fromLevel), static_cast<int>(Perf.toLevel));
            }
            if (Event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
            {
                const auto& Change = reinterpret_cast<const XrEventDataSessionStateChanged&>(Event);
                if (Change.session == Session)
                {
                    Focused = Change.state == XR_SESSION_STATE_FOCUSED;
                    if (Focused && Running)
                    {
                        ApplyPerformanceSettings("FOCUSED");
                    }
                    if (Change.state == XR_SESSION_STATE_READY && !Running)
                    {
                        XrSessionBeginInfo Info{};
                        Info.type = XR_TYPE_SESSION_BEGIN_INFO;
                        Info.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                        if (!Check(Calls.xrBeginSession(Session, &Info), "begin session"))
                            return false;
                        Running = true;
                        SpaceWarpSkipNextFrame = true;
                        SpaceWarpHistory.Invalidate();
                        RequestPreferredRefreshRate();
                        ApplyPerformanceSettings("READY");
                    }
                    if (Change.state == XR_SESSION_STATE_STOPPING)
                    {
                        if (Running && !Check(Calls.xrEndSession(Session), "end session"))
                            return false;
                        Running = false;
                        Focused = false;
                        SpaceWarpSkipNextFrame = true;
                        SpaceWarpHistory.Invalidate();
                        Tracking.Tracked.fill(false);
                    }
                    if (Change.state == XR_SESSION_STATE_LOSS_PENDING || Change.state == XR_SESSION_STATE_EXITING)
                    {
                        Failure = "OpenXR session ended or was lost";
                        return false;
                    }
                }
            }
            if (Event.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING)
            {
                const auto& Change = reinterpret_cast<const XrEventDataReferenceSpaceChangePending&>(Event);
                if (Change.session == Session && Change.referenceSpaceType == ReferenceType(Tracking.Space))
                {
                    SpaceChangeTime = Change.changeTime;
                    SpaceWarpSkipNextFrame = true;
                }
            }
            Event = {};
            Event.type = XR_TYPE_EVENT_DATA_BUFFER;
        }
    }

    void VrSystem::Impl::UpdatePose(std::size_t Index, const XrSpaceLocation& Location, bool Active)
    {
        constexpr auto Required = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
                                  XR_SPACE_LOCATION_POSITION_TRACKED_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
        Tracking.Update(Index, TrackingMatrix(Location.pose),
                        Active && (Location.locationFlags & Required) == Required);
    }

    bool VrSystem::Impl::Locate()
    {
        Frame = {};
        Frame.type = XR_TYPE_FRAME_STATE;
        XrFrameWaitInfo Wait{};
        Wait.type = XR_TYPE_FRAME_WAIT_INFO;
        if (!Check(Calls.xrWaitFrame(Session, &Wait, &Frame), "wait frame"))
            return false;
        XrFrameBeginInfo Begin{};
        Begin.type = XR_TYPE_FRAME_BEGIN_INFO;
        if (!Check(Calls.xrBeginFrame(Session, &Begin), "begin frame"))
            return false;
        Begun = true;
        if (SpaceChangeTime && Frame.predictedDisplayTime >= SpaceChangeTime)
        {
            SpaceChangeTime = 0;
            if (!CreateSpace(Tracking.Space))
                return false;
        }
        XrViewLocateInfo LocateInfo{};
        LocateInfo.type = XR_TYPE_VIEW_LOCATE_INFO;
        LocateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        LocateInfo.displayTime = Frame.predictedDisplayTime;
        LocateInfo.space = Space;
        for (auto& View : Views)
        {
            View = {};
            View.type = XR_TYPE_VIEW;
        }
        XrViewState State{};
        State.type = XR_TYPE_VIEW_STATE;
        uint32_t Count = 0;
        if (!Check(Calls.xrLocateViews(Session, &LocateInfo, &State, 2, &Count, Views.data()), "locate stereo views"))
            return false;
        constexpr auto Required = XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT;
        Frame.shouldRender = Frame.shouldRender && Count == 2 && (State.viewStateFlags & Required) == Required;
        XrSpaceLocation Head{};
        Head.type = XR_TYPE_SPACE_LOCATION;
        if (!Check(Calls.xrLocateSpace(ViewSpace, Space, Frame.predictedDisplayTime, &Head), "locate head"))
            return false;
        UpdatePose(0, Head);
        XrActiveActionSet Active{ActionSet, XR_NULL_PATH};
        XrActionsSyncInfo Sync{};
        Sync.type = XR_TYPE_ACTIONS_SYNC_INFO;
        Sync.countActiveActionSets = 1;
        Sync.activeActionSets = &Active;
        const auto SyncResult = Calls.xrSyncActions(Session, &Sync);
        if (SyncResult == XR_SESSION_NOT_FOCUSED)
        {
            Focused = false;
            Tracking.Tracked[1] = Tracking.Tracked[2] = false;
            return true;
        }
        if (!Check(SyncResult, "sync grip actions"))
            return false;
        for (std::size_t Hand = 0; Hand < 2; ++Hand)
        {
            XrActionStateGetInfo Info{};
            Info.type = XR_TYPE_ACTION_STATE_GET_INFO;
            Info.action = Grip;
            Info.subactionPath = Hands[Hand];
            XrActionStatePose Pose{};
            Pose.type = XR_TYPE_ACTION_STATE_POSE;
            if (!Check(Calls.xrGetActionStatePose(Session, &Info, &Pose), "read grip action"))
                return false;
            XrSpaceLocation Location{};
            Location.type = XR_TYPE_SPACE_LOCATION;
            if (Pose.isActive &&
                !Check(Calls.xrLocateSpace(GripSpaces[Hand], Space, Frame.predictedDisplayTime, &Location),
                       "locate grip"))
                return false;
            UpdatePose(Hand + 1, Location, Pose.isActive);
        }
        return true;
    }

    bool VrSystem::Impl::FinishFrame(bool Submitted)
    {
        if (!Begun)
            return true;
        const bool ColorReady = LayeredColor ? Waited[0] : (Waited[0] && Waited[1]);
        bool Success = true;
        const std::size_t ChainCount = LayeredColor ? 1u : 2u;
        for (std::size_t Eye = 0; Eye < ChainCount; ++Eye)
        {
            if (!Waited[Eye])
                continue;
            XrSwapchainImageReleaseInfo Info{};
            Info.type = XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
            Success = Check(Calls.xrReleaseSwapchainImage(Swapchains[Eye], &Info), "release eye") && Success;
            Acquired[Eye] = Waited[Eye] = false;
        }
        if (SpaceWarpMotionWaited)
        {
            XrSwapchainImageReleaseInfo Info{};
            Info.type = XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
            Success =
                Check(Calls.xrReleaseSwapchainImage(SpaceWarpMotionSwapchain, &Info), "release spacewarp motion") &&
                Success;
            SpaceWarpMotionAcquired = SpaceWarpMotionWaited = false;
        }
        if (SpaceWarpDepthWaited)
        {
            XrSwapchainImageReleaseInfo Info{};
            Info.type = XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
            Success =
                Check(Calls.xrReleaseSwapchainImage(SpaceWarpDepthSwapchain, &Info), "release spacewarp depth") &&
                Success;
            SpaceWarpDepthAcquired = SpaceWarpDepthWaited = false;
        }

        const bool SubmitProjection = Submitted && ColorReady && Success && Frame.shouldRender;
        const bool ChainSpaceWarp = SubmitProjection && SpaceWarpRenderedThisFrame && SpaceWarpAvailable &&
                                    SpaceWarpMotionSwapchain != XR_NULL_HANDLE &&
                                    SpaceWarpDepthSwapchain != XR_NULL_HANDLE;
        std::array<XrCompositionLayerProjectionView, 2> Projection{};
        std::array<XrCompositionLayerSpaceWarpInfoFB, 2> WarpViews{};
        for (std::size_t Eye = 0; Eye < 2; ++Eye)
        {
            Projection[Eye].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
            Projection[Eye].pose = Views[Eye].pose;
            Projection[Eye].fov = Views[Eye].fov;
            Projection[Eye].subImage.swapchain = LayeredColor ? Swapchains[0] : Swapchains[Eye];
            Projection[Eye].subImage.imageArrayIndex = LayeredColor ? static_cast<uint32_t>(Eye) : 0u;
            Projection[Eye].subImage.imageRect.extent = {static_cast<int32_t>(Configs[Eye].recommendedImageRectWidth),
                                                         static_cast<int32_t>(Configs[Eye].recommendedImageRectHeight)};
            if (ChainSpaceWarp)
            {
                auto& Warp = WarpViews[Eye];
                Warp = {};
                Warp.type = XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB;
                Warp.layerFlags = SpaceWarpSkipThisFrame ? XR_COMPOSITION_LAYER_SPACE_WARP_INFO_FRAME_SKIP_BIT_FB : 0u;
                Warp.appSpaceDeltaPose.orientation = {SpaceWarpDelta.Orientation.x, SpaceWarpDelta.Orientation.y,
                                                      SpaceWarpDelta.Orientation.z, SpaceWarpDelta.Orientation.w};
                Warp.appSpaceDeltaPose.position = {SpaceWarpDelta.Position.x, SpaceWarpDelta.Position.y,
                                                   SpaceWarpDelta.Position.z};
                // OpenDBC uses Standard-Z [0, 1] (0 = near, 1 = far).
                Warp.minDepth = 0.0f;
                Warp.maxDepth = 1.0f;
                Warp.nearZ = SpaceWarpNearZ;
                Warp.farZ = SpaceWarpFarZ;
                const XrRect2Di Rect{{0, 0},
                                     {static_cast<int32_t>(SpaceWarpWidth), static_cast<int32_t>(SpaceWarpHeight)}};
                Warp.motionVectorSubImage = {SpaceWarpMotionSwapchain, Rect, static_cast<uint32_t>(Eye)};
                Warp.depthSubImage = {SpaceWarpDepthSwapchain, Rect, static_cast<uint32_t>(Eye)};
                Projection[Eye].next = &Warp;
            }
        }

        XrCompositionLayerSettingsFB LayerSettings{};
        LayerSettings.type = XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB;
        LayerSettings.layerFlags = XR_COMPOSITION_LAYER_SETTINGS_NORMAL_SHARPENING_BIT_FB;

        XrCompositionLayerProjection Layer{};
        Layer.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION;
        Layer.next = (SubmitProjection && LayerSettingsEnabled) ? &LayerSettings : nullptr;
        Layer.space = Space;
        Layer.viewCount = 2;
        Layer.views = Projection.data();

        const auto* LayerPointer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&Layer);
        XrFrameEndInfo End{};
        End.type = XR_TYPE_FRAME_END_INFO;
        End.displayTime = Frame.predictedDisplayTime;
        End.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        End.layerCount = SubmitProjection ? 1u : 0u;
        End.layers = End.layerCount ? &LayerPointer : nullptr;

        const XrResult EndResult = Calls.xrEndFrame(Session, &End);
        Begun = false;
        SpaceWarpRenderedThisFrame = false;
        SpaceWarpSkipThisFrame = false;

        const auto IsOptionalRejection = [](XrResult Res)
        {
            return Res == XR_ERROR_LAYER_INVALID || Res == XR_ERROR_FEATURE_UNSUPPORTED ||
                   Res == XR_ERROR_RUNTIME_FAILURE;
        };
        if (SubmitProjection && ChainSpaceWarp && IsOptionalRejection(EndResult))
        {
            DBC_LOG_WARN("OpenXR rejected SpaceWarp submission ({}); disabling SpaceWarp", static_cast<int>(EndResult));
            SpaceWarpAvailable = false;
            return Success;
        }
        if (SubmitProjection && Layer.next != nullptr && IsOptionalRejection(EndResult))
        {
            DBC_LOG_WARN("OpenXR rejected composition layer sharpening ({}); disabling sharpening",
                         static_cast<int>(EndResult));
            LayerSettingsEnabled = false;
            return Success;
        }
        return Check(EndResult, "end frame") && Success;
    }
#endif

    bool VrSystem::RenderFrame(double DeltaSeconds, bool Retain2d)
    {
#if defined(OPENDBC_OPENXR)
        auto& State = *Impl_;
        if (!State.Enabled)
            return false;
        const auto Fail = [&]()
        {
            DBC_LOG_WARN("VR stopped: {}", State.Failure);
            State.Disable();
        };
        if (!State.PollEvents())
        {
            Fail();
            return false;
        }
        if (!State.Running)
            return false;

        auto& Gpu = State.Kernel.Gpu();
        auto& Renderer = State.Kernel.Renderer();
        auto& Camera = State.Kernel.Camera();

        if (State.Device)
        {
            // Poll completed GPU timings and feed dynamic foveation + benchmark stats before pacing.
            const double PeriodMs = State.Frame.predictedDisplayPeriod > 0
                                        ? static_cast<double>(State.Frame.predictedDisplayPeriod) * 1e-6
                                        : (State.CurrentRefreshRateHz > 0.0f
                                               ? 1000.0 / static_cast<double>(State.CurrentRefreshRateHz)
                                               : 11.111);
            double CompletedCpuMs = 0.0;
            while (const auto GpuMs = Gpu.PollFrameGpuTimeMs(&CompletedCpuMs))
            {
                Renderer.RecordGpuTiming(*GpuMs, Gpu.LastPassTimings());
                if (State.DynamicFoveation.Active())
                    (void)State.DynamicFoveation.Update(GpuMs, CompletedCpuMs, PeriodMs);
            }
            // Bound GPU work to 2 frames in flight before xrWaitFrame to prevent latency buildup.
            Gpu.WaitForInFlightFrames(2u);
        }

        if (!State.Locate())
        {
            Fail();
            return true;
        }
        if (!State.Frame.shouldRender)
        {
            if (!State.FinishFrame(false))
                Fail();
            return true;
        }

        const Uint64 FrameCpuStart = SDL_GetPerformanceCounter();
        const auto FrameCpuMs = [&]()
        {
            const Uint64 Freq = SDL_GetPerformanceFrequency();
            return Freq ? static_cast<double>(SDL_GetPerformanceCounter() - FrameCpuStart) * 1000.0 /
                              static_cast<double>(Freq)
                        : 0.0;
        };

        const auto Origin = State.Player() * State.Tracking.Origin();
        const int LogicalW = State.Kernel.Core().WindowWidth();
        const int LogicalH = State.Kernel.Core().WindowHeight();
        const float NearZ = Camera.ClampedNearPlane();
        const float FarZ = Camera.ClampedFarPlane();

        const auto BuildEyeView = [&](std::size_t Eye, Uint32 Width, Uint32 Height) -> RenderView
        {
            const auto& Fov = State.Views[Eye].fov;
            const auto Projection =
                VrTracking::Projection(Fov.angleLeft, Fov.angleRight, Fov.angleUp, Fov.angleDown, NearZ, FarZ);
            return RenderView{glm::inverse(Origin * TrackingMatrix(State.Views[Eye].pose)),
                              Projection,
                              Projection,
                              {0.0f, 0.0f, static_cast<float>(LogicalW), static_cast<float>(LogicalH)},
                              LogicalW,
                              LogicalH,
                              Width,
                              Height};
        };

        bool Success = true;
        State.LastFrameUsedMultiview = false;
        State.SpaceWarpRenderedThisFrame = false;
        State.SpaceWarpSkipThisFrame = false;

        if (State.LayeredColor)
        {
            uint32_t ImageIndex = 0;
            XrSwapchainImageAcquireInfo Acquire{};
            Acquire.type = XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;
            if (!State.Check(State.Calls.xrAcquireSwapchainImage(State.Swapchains[0], &Acquire, &ImageIndex),
                             "acquire layered stereo"))
            {
                Fail();
                return true;
            }
            State.Acquired[0] = true;
            XrSwapchainImageWaitInfo Wait{};
            Wait.type = XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;
            Wait.timeout = XR_INFINITE_DURATION;
            const auto WaitResult = State.Calls.xrWaitSwapchainImage(State.Swapchains[0], &Wait);
            if (WaitResult == XR_TIMEOUT_EXPIRED || !State.Check(WaitResult, "wait layered stereo"))
            {
                State.Failure = "XR layered stereo image wait failed";
                Fail();
                return true;
            }
            State.Waited[0] = true;
            if (ImageIndex >= State.ImageCounts[0] || !State.Images[0][ImageIndex])
            {
                State.Failure = "XR layered stereo image index out of bounds";
                Fail();
                return true;
            }

            SDL_GPUTexture* const SwapchainImage = State.Images[0][ImageIndex];
            const Uint32 EyeW = State.Configs[0].recommendedImageRectWidth;
            const Uint32 EyeH = State.Configs[0].recommendedImageRectHeight;
            const std::array<glm::vec4, 2> Tangents{EyeTangents(State.Views[0].fov), EyeTangents(State.Views[1].fov)};

            auto Frame = Renderer.PrepareFrame(DeltaSeconds, Retain2d, true);

            std::array<VrStereoEyeCamera, 2> EyeCameras{};
            for (std::size_t Eye = 0; Eye < 2; ++Eye)
            {
                EyeCameras[Eye].EyeToWorld = Origin * TrackingMatrix(State.Views[Eye].pose);
                EyeCameras[Eye].Tangents = Tangents[Eye];
                EyeCameras[Eye].Near = NearZ;
                EyeCameras[Eye].Far = FarZ;
            }
            VrCullingCamera CullingCam{};
            const bool CanMultiview = State.MultiviewRequested && !State.MultiviewRuntimeFailed &&
                                      Gpu.SupportsMultiview() && TryVrCullingView(EyeCameras, CullingCam);

            bool RanMultiview = false;
            const VrRasterizationRateMap* ActiveRrm = nullptr;

            if (CanMultiview)
            {
                RenderView RefView{CullingCam.WorldToView,
                                   CullingCam.Projection,
                                   CullingCam.Projection,
                                   {0.0f, 0.0f, static_cast<float>(LogicalW), static_cast<float>(LogicalH)},
                                   LogicalW,
                                   LogicalH,
                                   EyeW,
                                   EyeH};
                RefView.StereoEyePositions = CullingCam.EyePositions;

                StereoRenderView Stereo{RefView};
                for (std::size_t Eye = 0; Eye < 2; ++Eye)
                {
                    Stereo.EyeWorldToView[Eye] = glm::inverse(EyeCameras[Eye].EyeToWorld);
                    Stereo.EyeProjection[Eye] = VrProjectionFromTangents(Tangents[Eye], NearZ, FarZ);
                    Stereo.EyeAdditiveProjection[Eye] = Stereo.EyeProjection[Eye];
                    Stereo.EyeExtents[Eye] = {EyeW, EyeH};
                    Stereo.EyeOrigins[Eye] = {0u, 0u};
                }

                if (Renderer.BuildPreparedStereoView(Stereo, State.Geometry[0], Frame) &&
                    !State.Geometry[0].HasCustomEffects)
                {
                    // Resolve active foveation level & map/RRM source for this frame.
                    const auto& Caps = Gpu.Capabilities();
                    const VrFoveationLevel DesiredLevel = State.DynamicFoveation.Active()
                                                              ? State.DynamicFoveation.Level()
                                                              : (ValidStaticVrFoveationLevel(State.FoveationSetting)
                                                                     ? State.FoveationSetting
                                                                     : VrFoveationLevel::Off);
                    const bool FoveationWanted = DesiredLevel != VrFoveationLevel::Off && Caps.FoveationSupported;
                    SDL_GPUTexture* NativeFovTexture = nullptr;
                    if (FoveationWanted && State.NativeFoveationAvailable && State.Calls.GetSwapchainFoveationTexture)
                    {
                        if (State.SyncNativeFoveationProfile(DesiredLevel))
                        {
                            NativeFovTexture = State.Calls.GetSwapchainFoveationTexture(State.Device, SwapchainImage);
                        }
                    }

                    const VrFoveationSelection FovSelection = SelectVrFoveationSource(
                        FoveationWanted, true, true, Caps.Foveation.supports_layered_map, {EyeW, EyeH}, {EyeW, EyeH},
                        NativeFovTexture, State.NativeFoveationFallbackForced, Caps.Foveation.method);

                    SDL_GPUTexture* BoundFoveationMap = nullptr;
                    SDL_GPURasterizationRateMap* BoundRrm = nullptr;
                    bool SubsampledTarget = false;
                    bool RrmUnpack = false;
                    State.EffectiveFoveation = VrFoveationLevel::Off;
                    State.ActiveFoveationSource = VrFoveationSource::None;

                    if (FovSelection.Source == VrFoveationSource::NativeSwapchain && FovSelection.NativeTexture)
                    {
                        BoundFoveationMap = FovSelection.NativeTexture;
                        State.EffectiveFoveation = DesiredLevel;
                        State.ActiveFoveationSource = VrFoveationSource::NativeSwapchain;
                    }
                    else if (FovSelection.Source == VrFoveationSource::RasterizationRateMap)
                    {
                        if (State.RasterizationRateMap.Prepare(State.Device, {EyeW, EyeH}, Tangents, DesiredLevel))
                        {
                            BoundRrm = State.RasterizationRateMap.Handle();
                            ActiveRrm = &State.RasterizationRateMap;
                            RrmUnpack = State.RasterizationRateMap.Compressed();
                            State.EffectiveFoveation = DesiredLevel;
                            State.ActiveFoveationSource = VrFoveationSource::RasterizationRateMap;
                        }
                    }
                    else if (FovSelection.Source == VrFoveationSource::AppDensityMap)
                    {
                        const SDL_GPUSampleCount MapSamples =
                            (State.RequestedMsaa != SDL_GPU_SAMPLECOUNT_1 && Gpu.SupportsMultiviewMsaa())
                                ? State.RequestedMsaa
                                : SDL_GPU_SAMPLECOUNT_1;
                        if (State.FoveationMap.Prepare(State.Device, {EyeW, EyeH}, Tangents, MapSamples, DesiredLevel))
                        {
                            BoundFoveationMap = State.FoveationMap.Handle();
                            SubsampledTarget = Caps.Foveation.method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP &&
                                               Caps.Foveation.supports_subsampled_attachments;
                            State.EffectiveFoveation = DesiredLevel;
                            State.ActiveFoveationSource = VrFoveationSource::AppDensityMap;
                        }
                    }

                    const bool NeedsDepthStore = State.Geometry[0].HasShadow || State.Geometry[0].HasReflection;
                    VrLayeredTargetConfig TargetConfig{};
                    TargetConfig.SwapchainImage = SwapchainImage;
                    TargetConfig.SwapchainFormat = State.Format;
                    TargetConfig.CopySource = State.CopySource;
                    TargetConfig.Width = EyeW;
                    TargetConfig.Height = EyeH;
                    TargetConfig.RequestedSamples = State.RequestedMsaa;
                    TargetConfig.NeedsDepthStore = NeedsDepthStore;
                    TargetConfig.Subsampled = SubsampledTarget;
                    TargetConfig.RrmUnpack = RrmUnpack;
                    TargetConfig.FoveationMap = BoundFoveationMap;
                    TargetConfig.RasterizationRateMap = BoundRrm;

                    GpuStereoRenderTarget StereoTarget{};
                    GpuCommandBuffer Commands(SDL_AcquireGPUCommandBuffer(State.Device));
                    if (Commands.Get() && State.Presenter.LayeredTarget(TargetConfig, StereoTarget))
                    {
                        Gpu.BeginFrameTiming(Commands.Get(), false);
                        bool Recorded =
                            Renderer.UploadPreparedViews(std::span<PreparedViewGeometry>(&State.Geometry[0], 1),
                                                         Commands.Get(), true) &&
                            Renderer.RecordPreparedStereoView(Stereo, StereoTarget, State.Geometry[0], Commands.Get(),
                                                              Frame);
                        if (!Recorded)
                        {
                            Gpu.CancelFrameTiming(Commands.Get());
                            Commands.Abandon();
                            State.MultiviewRuntimeFailed = true;
                            DBC_LOG_WARN("Single-pass VR multiview failed; falling back to 2-pass stereo");
                        }
                        else
                        {
                            // Optional Application SpaceWarp motion + Standard-Z depth pass.
                            State.PrepareSpaceWarpSwapchains();
                            if (State.SpaceWarpRequested && State.SpaceWarpAvailable &&
                                State.SpaceWarpMotionSwapchain != XR_NULL_HANDLE &&
                                State.SpaceWarpDepthSwapchain != XR_NULL_HANDLE)
                            {
                                uint32_t MotionIdx = 0;
                                uint32_t DepthIdx = 0;
                                XrSwapchainImageAcquireInfo WarpAcquire{};
                                WarpAcquire.type = XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;
                                XrSwapchainImageWaitInfo WarpWait{};
                                WarpWait.type = XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;
                                WarpWait.timeout = XR_INFINITE_DURATION;
                                const bool MotionOk =
                                    XR_SUCCEEDED(State.Calls.xrAcquireSwapchainImage(State.SpaceWarpMotionSwapchain,
                                                                                     &WarpAcquire, &MotionIdx)) &&
                                    (State.SpaceWarpMotionAcquired = true) &&
                                    XR_SUCCEEDED(State.Calls.xrWaitSwapchainImage(State.SpaceWarpMotionSwapchain,
                                                                                  &WarpWait)) &&
                                    (State.SpaceWarpMotionWaited = true) &&
                                    MotionIdx < State.SpaceWarpMotionImageCount &&
                                    State.SpaceWarpMotionImages[MotionIdx] != nullptr;
                                const bool DepthOk =
                                    MotionOk &&
                                    XR_SUCCEEDED(State.Calls.xrAcquireSwapchainImage(State.SpaceWarpDepthSwapchain,
                                                                                     &WarpAcquire, &DepthIdx)) &&
                                    (State.SpaceWarpDepthAcquired = true) &&
                                    XR_SUCCEEDED(State.Calls.xrWaitSwapchainImage(State.SpaceWarpDepthSwapchain,
                                                                                  &WarpWait)) &&
                                    (State.SpaceWarpDepthWaited = true) && DepthIdx < State.SpaceWarpDepthImageCount &&
                                    State.SpaceWarpDepthImages[DepthIdx] != nullptr;
                                if (DepthOk)
                                {
                                    GpuSpaceWarpTarget WarpTarget{};
                                    WarpTarget.Motion = State.SpaceWarpMotionImages[MotionIdx];
                                    WarpTarget.Depth = State.SpaceWarpDepthImages[DepthIdx];
                                    WarpTarget.MotionFormat = State.SpaceWarpMotionFormat;
                                    WarpTarget.DepthFormat = State.SpaceWarpDepthFormat;
                                    WarpTarget.Width = State.SpaceWarpWidth;
                                    WarpTarget.Height = State.SpaceWarpHeight;
                                    const bool HadHistory = State.SpaceWarpHistory.HasHistory();
                                    const glm::mat4 PrevOrigin = State.SpaceWarpHistory.PreviousOriginToWorld();
                                    if (Renderer.RecordSpaceWarpPass(Stereo, WarpTarget, State.Geometry[0],
                                                                     State.SpaceWarpHistory, Commands.Get()))
                                    {
                                        State.SpaceWarpDelta = HadHistory ? ComputeSpaceWarpDelta(PrevOrigin, Origin)
                                                                          : VrSpaceWarpDeltaPose{};
                                        State.SpaceWarpSkipThisFrame = State.SpaceWarpSkipNextFrame || !HadHistory;
                                        State.SpaceWarpNearZ = NearZ;
                                        State.SpaceWarpFarZ = FarZ;
                                        State.SpaceWarpRenderedThisFrame = true;
                                        State.SpaceWarpHistory.CommitFrame(Stereo.EyeProjection, Stereo.EyeWorldToView,
                                                                           Origin);
                                        State.SpaceWarpSkipNextFrame = false;
                                    }
                                }
                            }

                            Recorded = State.Presenter.PresentLayered(Commands.Get(), SwapchainImage, State.Preview,
                                                                      ActiveRrm);
                            if (Recorded)
                            {
                                if (!State.Presenter.Mirror(Commands) && !State.WarnedMirror)
                                {
                                    DBC_LOG_WARN("VR window preview unavailable: {}", SDL_GetError());
                                    State.WarnedMirror = true;
                                }
                                Recorded = Gpu.SubmitFrame(Commands, FrameCpuMs(), true);
                            }
                            else
                            {
                                Gpu.CancelFrameTiming(Commands.Get());
                                Commands.Abandon();
                            }
                            Success = Recorded;
                            RanMultiview = true;
                            State.LastFrameUsedMultiview = true;
                        }
                    }
                    else
                    {
                        Commands.Abandon();
                        Success = false;
                        RanMultiview = true;
                    }
                }
            }

            if (!RanMultiview)
            {
                // Transparent 2-pass stereo fallback into layers 0/1 of the 2-layer swapchain (e.g. LOAD EFFECT).
                State.EffectiveFoveation = VrFoveationLevel::Off;
                State.ActiveFoveationSource = VrFoveationSource::None;
                State.SpaceWarpSkipNextFrame = true;
                State.SpaceWarpHistory.Invalidate();

                VrLayeredTargetConfig SeedConfig{};
                SeedConfig.SwapchainImage = SwapchainImage;
                SeedConfig.SwapchainFormat = State.Format;
                SeedConfig.CopySource = State.CopySource;
                SeedConfig.Width = EyeW;
                SeedConfig.Height = EyeH;
                GpuStereoRenderTarget Ignored{};
                std::array<GpuRenderTarget, 2> EyeTargets{};
                GpuCommandBuffer Commands(SDL_AcquireGPUCommandBuffer(State.Device));
                if (!Commands.Get() || !State.Presenter.LayeredTarget(SeedConfig, Ignored) ||
                    !State.Presenter.LayeredFallbackTargets(EyeTargets))
                {
                    State.Failure = "XR layered fallback target setup failed";
                    Commands.Abandon();
                    Fail();
                    return true;
                }
                Gpu.BeginFrameTiming(Commands.Get(), false);
                std::array<std::optional<RenderView>, 2> EyeViews;
                for (std::size_t Eye = 0; Eye < 2; ++Eye)
                {
                    EyeViews[Eye].emplace(BuildEyeView(Eye, EyeW, EyeH));
                    Success = Renderer.BuildPreparedView(*EyeViews[Eye], State.Geometry[Eye], Frame) && Success;
                }
                Success = Success && Renderer.UploadPreparedViews(State.Geometry, Commands.Get(), true);
                for (std::size_t Eye = 0; Success && Eye < 2; ++Eye)
                {
                    Success = Renderer.RecordPreparedView(*EyeViews[Eye], EyeTargets[Eye], State.Geometry[Eye],
                                                          Commands.Get(), Frame);
                }
                Success = Success && State.Presenter.PresentLayered(Commands.Get(), SwapchainImage, State.Preview);
                if (Success)
                {
                    if (!State.Presenter.Mirror(Commands) && !State.WarnedMirror)
                    {
                        DBC_LOG_WARN("VR window preview unavailable: {}", SDL_GetError());
                        State.WarnedMirror = true;
                    }
                    Success = Gpu.SubmitFrame(Commands, FrameCpuMs(), true);
                }
                else
                {
                    Gpu.CancelFrameTiming(Commands.Get());
                    Commands.Abandon();
                }
            }

            const bool Ended = State.FinishFrame(Success);
            if (Success && Ended)
            {
                State.Presenter.Commit();
                Renderer.FinalizeFrame(Frame);
            }
            if (!Success || !Ended)
            {
                if (!Success)
                    State.Failure = "XR rendering or GPU submission failed";
                Fail();
            }
            return true;
        }

        // Legacy / fallback 2x 1-layer per-eye swapchain path.
        std::array<SDL_GPUTexture*, 2> Images{};
        std::array<Uint32, 2> Widths{}, Heights{};
        for (std::size_t Eye = 0; Eye < 2; ++Eye)
        {
            uint32_t Index = 0;
            XrSwapchainImageAcquireInfo Acquire{};
            Acquire.type = XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;
            if (!State.Check(State.Calls.xrAcquireSwapchainImage(State.Swapchains[Eye], &Acquire, &Index),
                             "acquire eye"))
            {
                Fail();
                return true;
            }
            State.Acquired[Eye] = true;
            XrSwapchainImageWaitInfo Wait{};
            Wait.type = XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;
            Wait.timeout = XR_INFINITE_DURATION;
            const auto Result = State.Calls.xrWaitSwapchainImage(State.Swapchains[Eye], &Wait);
            if (Result == XR_TIMEOUT_EXPIRED || !State.Check(Result, "wait eye"))
            {
                State.Failure = "XR eye image wait failed";
                Fail();
                return true;
            }
            State.Waited[Eye] = true;
            if (Index >= State.ImageCounts[Eye])
            {
                State.Failure = "XR image index out of bounds";
                Fail();
                return true;
            }
            Images[Eye] = State.Images[Eye][Index];
            Widths[Eye] = State.Configs[Eye].recommendedImageRectWidth;
            Heights[Eye] = State.Configs[Eye].recommendedImageRectHeight;
        }
        std::array<GpuRenderTarget, 2> Targets{};
        GpuCommandBuffer Commands(SDL_AcquireGPUCommandBuffer(State.Device));
        if (!Commands.Get() ||
            !State.Presenter.Targets(Images, State.Format, State.CopySource, Widths, Heights, Targets))
        {
            State.Failure = "XR render target setup failed";
            Commands.Abandon();
            Fail();
            return true;
        }
        auto Frame = Renderer.PrepareFrame(DeltaSeconds, Retain2d, true);
        Gpu.BeginFrameTiming(Commands.Get(), false);
        std::array<std::optional<RenderView>, 2> RenderViews;
        for (std::size_t Eye = 0; Eye < 2; ++Eye)
        {
            RenderViews[Eye].emplace(BuildEyeView(Eye, Widths[Eye], Heights[Eye]));
            Success = Renderer.BuildPreparedView(*RenderViews[Eye], State.Geometry[Eye], Frame) && Success;
        }
        Success = Success && Renderer.UploadPreparedViews(State.Geometry, Commands.Get(), true);
        for (std::size_t Eye = 0; Success && Eye < 2; ++Eye)
            Success = Renderer.RecordPreparedView(*RenderViews[Eye], Targets[Eye], State.Geometry[Eye], Commands.Get(),
                                                  Frame);
        Success = Success && State.Presenter.Present(Commands.Get(), Images, State.Preview);
        if (Success)
        {
            if (!State.Presenter.Mirror(Commands) && !State.WarnedMirror)
            {
                DBC_LOG_WARN("VR window preview unavailable: {}", SDL_GetError());
                State.WarnedMirror = true;
            }
            Success = Gpu.SubmitFrame(Commands, FrameCpuMs(), true);
        }
        else
        {
            Gpu.CancelFrameTiming(Commands.Get());
            Commands.Abandon();
        }
        const bool Ended = State.FinishFrame(Success);
        if (Success && Ended)
        {
            State.Presenter.Commit();
            Renderer.FinalizeFrame(Frame);
        }
        if (!Success || !Ended)
        {
            if (!Success)
                State.Failure = "XR rendering or GPU submission failed";
            Fail();
        }
        return true;
#else
        (void)DeltaSeconds;
        (void)Retain2d;
        return false;
#endif
    }

    SDL_Surface* VrSystem::CapturePreview()
    {
        return Impl_->Presenter.Capture();
    }
} // namespace dbc
