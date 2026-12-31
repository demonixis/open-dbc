#pragma once

#include <SDL3/SDL_gpu.h>
#include <array>
#include <cstdint>
#include <glm/glm.hpp>
#include <optional>
#include <span>
#include <vector>

namespace dbc
{
    enum class VrFoveationLevel : std::uint32_t
    {
        Off = 0,
        Low = 1,
        Medium = 2,
        High = 3,
        Auto = 4
    };

    inline constexpr std::size_t VrStaticFoveationLevelCount = 4u;

    [[nodiscard]] constexpr bool ValidVrFoveationLevel(VrFoveationLevel Level)
    {
        return Level <= VrFoveationLevel::Auto;
    }

    [[nodiscard]] constexpr bool ValidStaticVrFoveationLevel(VrFoveationLevel Level)
    {
        return Level <= VrFoveationLevel::High;
    }

    enum class VrFoveationSource : std::uint8_t
    {
        None = 0,
        AppDensityMap,
        NativeSwapchain,
        RasterizationRateMap
    };

    struct VrFoveationSelection
    {
        VrFoveationSource Source = VrFoveationSource::None;
        SDL_GPUTexture* NativeTexture = nullptr;
        bool operator==(const VrFoveationSelection&) const = default;
    };

    struct VrFoveationEyeProjection
    {
        glm::vec2 OpticalAxisInTiles{};
        glm::vec2 TileStep{};
        bool operator==(const VrFoveationEyeProjection&) const = default;
    };

    struct VrRrmRateProfile
    {
        std::vector<float> Horizontal;
        std::vector<float> Vertical;
        bool operator==(const VrRrmRateProfile&) const = default;
    };

    struct VrRrmAxisSegment
    {
        Uint32 ScreenStart = 0;  // Inclusive logical pixel start.
        Uint32 ScreenEnd = 0;    // Exclusive logical pixel end.
        float PhysicalStart = 0; // Physical texel coordinate at ScreenStart.
        float PhysicalEnd = 0;   // Physical texel coordinate at ScreenEnd.
        bool operator==(const VrRrmAxisSegment&) const = default;
    };

    struct VrRrmLayerUnpackPlan
    {
        Uint32 PhysicalWidth = 0;
        Uint32 PhysicalHeight = 0;
        bool Compressed = false;
        std::vector<VrRrmAxisSegment> XSegments;
        std::vector<VrRrmAxisSegment> YSegments;
    };

    // Pure foveation pattern and selection helpers (headless-testable without GPU).
    [[nodiscard]] unsigned VrFoveationFragmentSize(VrFoveationLevel Level, glm::vec2 DeltaFromOpticalAxis);

    [[nodiscard]] std::optional<VrFoveationEyeProjection> ProjectVrFoveationEye(glm::vec4 Tangents,
                                                                                glm::uvec2 SceneExtent,
                                                                                glm::uvec2 TileExtent);

    [[nodiscard]] unsigned VrFoveationTileFragmentSize(VrFoveationLevel Level, glm::uvec2 Tile,
                                                       std::span<const VrFoveationEyeProjection> Eyes);

    [[nodiscard]] Uint8 VrFoveationRateCode(Uint16 SupportedRates, unsigned DesiredSize);

    [[nodiscard]] constexpr Uint8 VrFoveationDensityByte(unsigned DesiredSize)
    {
        // Round up so UNORM values stay >= 1/size (127/255 < 0.5 snaps down to 4x4 on Adreno).
        return DesiredSize <= 1u ? 255u : (DesiredSize == 2u ? 128u : (DesiredSize == 4u ? 64u : 0u));
    }

    [[nodiscard]] bool VrFoveationCapabilitiesSupportSamples(const SDL_GPUFoveationCapabilities& Caps,
                                                             SDL_GPUSampleCount Samples);

    [[nodiscard]] bool SupportsVrFoveation(SDL_GPUDevice* Device, SDL_GPUSampleCount Samples);

    // Chooses native XR_FB_foveation_vulkan swapchain FDM when layout & extent match, Metal RRM on Apple GPUs,
    // or app-owned FDM/VRS density maps otherwise.
    [[nodiscard]] VrFoveationSelection SelectVrFoveationSource(
        bool FoveationEnabled, bool Multiview, bool LayeredTarget, bool SupportsLayeredMap, glm::uvec2 SceneExtent,
        glm::uvec2 SwapchainExtent, SDL_GPUTexture* NativeTexture, bool NativeFallbackForced = false,
        SDL_GPUFoveationMethod Method = SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP);

    [[nodiscard]] std::optional<VrRrmRateProfile> BuildVrRrmRateProfile(VrFoveationLevel Level, glm::vec4 Tangents,
                                                                        glm::uvec2 ScreenExtent,
                                                                        glm::uvec2 Granularity);

    // Decomposes monotonic pixel-center physical coordinates into exact integer-pixel piecewise-linear segments
    // strictly clamped to [MinPhysical, MaxPhysical] so linear unpack sampling never reads unwritten texels.
    [[nodiscard]] std::vector<VrRrmAxisSegment> BuildVrRrmAxisSegments(std::span<const float> PhysicalCenters,
                                                                       float MinPhysical, float MaxPhysical,
                                                                       float Tolerance = 0.02f);

    // Dynamic foveation hysteresis controller driven by SDL_GetGPUFenceCommandBufferTimeNS GPU frame timings.
    class VrDynamicFoveation
    {
      public:
        bool Configure(bool Enabled, VrFoveationLevel Ceiling);

        [[nodiscard]] bool Active() const
        {
            return Active_;
        }

        [[nodiscard]] VrFoveationLevel Level() const
        {
            return Level_;
        }

        [[nodiscard]] bool CanIncrease() const
        {
            return Active_ && Level_ < Ceiling_;
        }

        // Returns true when the effective static foveation level changed.
        bool Update(std::optional<double> GpuMs, double CpuMs, double PeriodMs);

      private:
        bool Active_ = false;
        VrFoveationLevel Ceiling_ = VrFoveationLevel::High;
        VrFoveationLevel Level_ = VrFoveationLevel::Off;
        int Pressure_ = 0;
        double MissingMs_ = 0.0;
    };

    // App-owned Vulkan FDM (R8G8_UNORM) / Vulkan FSR & D3D12 VRS (R8_UINT) foveation map cache.
    class VrFoveationMap
    {
      public:
        VrFoveationMap() = default;
        ~VrFoveationMap();
        VrFoveationMap(const VrFoveationMap&) = delete;
        VrFoveationMap& operator=(const VrFoveationMap&) = delete;

        bool Prewarm(SDL_GPUDevice* Device, std::span<const glm::uvec2> Extents, std::span<const glm::vec4> EyeTangents,
                     SDL_GPUSampleCount Samples);

        bool Prepare(SDL_GPUDevice* Device, glm::uvec2 SceneExtent, std::span<const glm::vec4> EyeTangents,
                     SDL_GPUSampleCount Samples, VrFoveationLevel Level);

        void Reset();

        [[nodiscard]] bool Empty() const
        {
            return Entries_.empty();
        }

        [[nodiscard]] SDL_GPUTexture* Handle() const
        {
            return ActiveTexture_;
        }

      private:
        static constexpr std::size_t MaxCachedExtents = 8u;

        struct CachedExtent
        {
            glm::uvec2 Extent{};
            std::array<VrFoveationEyeProjection, 2> Eyes{};
            std::size_t EyeCount = 0;
            std::array<SDL_GPUTexture*, VrStaticFoveationLevelCount> Levels{};
            std::uint64_t LastUsed = 0;
        };

        void ReleaseEntry(CachedExtent& Entry);
        [[nodiscard]] std::optional<std::size_t> FindEntry(glm::uvec2 Extent,
                                                           const std::array<VrFoveationEyeProjection, 2>& Projections,
                                                           std::size_t EyeCount) const;
        void EvictOldestIfFull();

        SDL_GPUDevice* Device_ = nullptr;
        SDL_GPUSampleCount Samples_ = SDL_GPU_SAMPLECOUNT_1;
        SDL_GPUTexture* ActiveTexture_ = nullptr;
        std::vector<CachedExtent> Entries_;
        std::size_t ActiveEntry_ = 0;
        VrFoveationLevel ActiveLevel_ = VrFoveationLevel::Off;
        std::uint64_t UseCounter_ = 0;
    };

    // Metal parametric MTLRasterizationRateMap cache with piecewise-linear unpack geometry.
    class VrRasterizationRateMap
    {
      public:
        VrRasterizationRateMap() = default;
        ~VrRasterizationRateMap();
        VrRasterizationRateMap(const VrRasterizationRateMap&) = delete;
        VrRasterizationRateMap& operator=(const VrRasterizationRateMap&) = delete;

        bool Prepare(SDL_GPUDevice* Device, glm::uvec2 SceneExtent, std::span<const glm::vec4> EyeTangents,
                     VrFoveationLevel Level);

        void Reset();

        [[nodiscard]] bool Empty() const
        {
            return Entries_.empty();
        }

        [[nodiscard]] SDL_GPURasterizationRateMap* Handle() const;
        [[nodiscard]] bool Compressed() const;
        [[nodiscard]] const VrRrmLayerUnpackPlan& LayerPlan(std::size_t Layer) const;
        [[nodiscard]] std::size_t ParameterDataBytes() const;

      private:
        static constexpr std::size_t MaxCachedExtents = 8u;

        struct CachedLevel
        {
            SDL_GPURasterizationRateMap* Map = nullptr;
            std::array<VrRrmLayerUnpackPlan, 2> Layers{};
            std::size_t LayerCount = 0;
            std::size_t ParameterBytes = 0;
        };

        struct CachedExtent
        {
            glm::uvec2 Extent{};
            std::array<VrFoveationEyeProjection, 2> Eyes{};
            std::size_t EyeCount = 0;
            std::array<CachedLevel, VrStaticFoveationLevelCount> Levels{};
            std::uint64_t LastUsed = 0;
        };

        void ReleaseEntry(CachedExtent& Entry);
        [[nodiscard]] std::optional<std::size_t> FindEntry(glm::uvec2 Extent,
                                                           const std::array<VrFoveationEyeProjection, 2>& Projections,
                                                           std::size_t EyeCount) const;
        void EvictOldestIfFull();

        SDL_GPUDevice* Device_ = nullptr;
        std::vector<CachedExtent> Entries_;
        std::size_t ActiveEntry_ = 0;
        VrFoveationLevel ActiveLevel_ = VrFoveationLevel::Off;
        bool HasActive_ = false;
        std::uint64_t UseCounter_ = 0;
    };
} // namespace dbc
