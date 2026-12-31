#include "vr_foveation.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace dbc
{
    namespace
    {
        constexpr Uint32 MaxFoveationExtent = 16384u;
        constexpr std::uint64_t UploadOffsetAlignment = 512u;
        constexpr Uint32 UploadRowAlignment = 256u;

        [[nodiscard]] Uint32 AlignUpU32(Uint32 Value, Uint32 Alignment)
        {
            return (Value + Alignment - 1u) / Alignment * Alignment;
        }

        [[nodiscard]] std::uint64_t AlignUpU64(std::uint64_t Value, std::uint64_t Alignment)
        {
            return (Value + Alignment - 1u) / Alignment * Alignment;
        }

        struct FoveationBatchUpload
        {
            glm::uvec2 Extent{};
            std::array<VrFoveationEyeProjection, 2> Projections{};
            std::size_t EyeCount = 0;
            SDL_GPUTextureCreateInfo Info{};
            Uint32 BytesPerTexel = 1;
            Uint32 RowBytes = 0;
            Uint32 PixelsPerRow = 0;
            std::uint64_t StagingOffset = 0;
            std::uint64_t LayerStride = 0;
            std::uint64_t LevelStride = 0;
            std::array<SDL_GPUTexture*, VrStaticFoveationLevelCount> Textures{};
        };

        void WriteMapLayer(Uint8* Data, Uint32 RowBytes, Uint32 BytesPerTexel, glm::uvec2 Grid, VrFoveationLevel Level,
                           std::span<const VrFoveationEyeProjection> Eyes, const std::array<Uint8, 5>& EncodedSizes)
        {
            for (Uint32 Y = 0; Y < Grid.y; ++Y)
            {
                Uint8* Row = Data + static_cast<std::size_t>(Y) * RowBytes;
                for (Uint32 X = 0; X < Grid.x; ++X)
                {
                    Uint8* Texel = Row + static_cast<std::size_t>(X) * BytesPerTexel;
                    const unsigned Size = VrFoveationTileFragmentSize(Level, {X, Y}, Eyes);
                    Texel[0] = EncodedSizes[Size];
                    if (BytesPerTexel == 2u)
                    {
                        Texel[1] = Texel[0];
                    }
                }
            }
        }

        bool UploadFoveationBatch(SDL_GPUDevice* Device, std::vector<FoveationBatchUpload>& Batch,
                                  Uint16 SupportedRates)
        {
            if (Batch.empty())
            {
                return true;
            }
            std::uint64_t TotalBytes = 0;
            for (auto& Item : Batch)
            {
                Item.BytesPerTexel = Item.Info.format == SDL_GPU_TEXTUREFORMAT_R8G8_UNORM ? 2u : 1u;
                Item.RowBytes = AlignUpU32(Item.Info.width * Item.BytesPerTexel, UploadRowAlignment);
                Item.PixelsPerRow = Item.RowBytes / Item.BytesPerTexel;
                const std::uint64_t LayerBytes = static_cast<std::uint64_t>(Item.RowBytes) * Item.Info.height;
                Item.LayerStride = AlignUpU64(LayerBytes, UploadOffsetAlignment);
                Item.LevelStride = Item.LayerStride * Item.Info.layer_count_or_depth;
                Item.StagingOffset = TotalBytes;
                TotalBytes += Item.LevelStride * Item.Textures.size();
                if (TotalBytes > std::numeric_limits<Uint32>::max())
                {
                    return SDL_SetError("VR foveation map upload exceeds GPU staging limit");
                }
            }

            const SDL_GPUTransferBufferCreateInfo TransferInfo{SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                                                               static_cast<Uint32>(TotalBytes), 0};
            SDL_GPUTransferBuffer* Staging = SDL_CreateGPUTransferBuffer(Device, &TransferInfo);
            if (!Staging)
            {
                return false;
            }
            auto* Mapped = static_cast<Uint8*>(SDL_MapGPUTransferBuffer(Device, Staging, false));
            if (!Mapped)
            {
                SDL_ReleaseGPUTransferBuffer(Device, Staging);
                return false;
            }

            const std::array<Uint8, 5> Densities{0u, VrFoveationDensityByte(1u), VrFoveationDensityByte(2u), 0u,
                                                 VrFoveationDensityByte(4u)};
            const std::array<Uint8, 5> VrsCodes{0u, 0u, VrFoveationRateCode(SupportedRates, 2u), 0u,
                                                VrFoveationRateCode(SupportedRates, 4u)};
            for (const auto& Item : Batch)
            {
                const auto& Encoded = Item.Info.format == SDL_GPU_TEXTUREFORMAT_R8G8_UNORM ? Densities : VrsCodes;
                const auto Eyes = std::span<const VrFoveationEyeProjection>(Item.Projections).first(Item.EyeCount);
                for (std::size_t LevelIndex = 0; LevelIndex < Item.Textures.size(); ++LevelIndex)
                {
                    const auto Level = static_cast<VrFoveationLevel>(LevelIndex);
                    Uint8* LevelBase = Mapped + Item.StagingOffset + LevelIndex * Item.LevelStride;
                    for (Uint32 Layer = 0; Layer < Item.Info.layer_count_or_depth; ++Layer)
                    {
                        const auto LayerEyes = Item.Info.layer_count_or_depth == 1u ? Eyes : Eyes.subspan(Layer, 1u);
                        WriteMapLayer(LevelBase + Layer * Item.LayerStride, Item.RowBytes, Item.BytesPerTexel,
                                      {Item.Info.width, Item.Info.height}, Level, LayerEyes, Encoded);
                    }
                }
            }
            SDL_UnmapGPUTransferBuffer(Device, Staging);

            SDL_GPUCommandBuffer* Commands = SDL_AcquireGPUCommandBuffer(Device);
            if (!Commands)
            {
                SDL_ReleaseGPUTransferBuffer(Device, Staging);
                return false;
            }
            SDL_GPUCopyPass* Copy = SDL_BeginGPUCopyPass(Commands);
            if (!Copy)
            {
                SDL_CancelGPUCommandBuffer(Commands);
                SDL_ReleaseGPUTransferBuffer(Device, Staging);
                return false;
            }
            for (const auto& Item : Batch)
            {
                for (std::size_t LevelIndex = 0; LevelIndex < Item.Textures.size(); ++LevelIndex)
                {
                    const std::uint64_t BaseOffset = Item.StagingOffset + LevelIndex * Item.LevelStride;
                    for (Uint32 Layer = 0; Layer < Item.Info.layer_count_or_depth; ++Layer)
                    {
                        const SDL_GPUTextureTransferInfo Source{
                            Staging, static_cast<Uint32>(BaseOffset + Layer * Item.LayerStride), Item.PixelsPerRow,
                            Item.Info.height};
                        const SDL_GPUTextureRegion Target{Item.Textures[LevelIndex],
                                                          0u,
                                                          Layer,
                                                          0u,
                                                          0u,
                                                          0u,
                                                          Item.Info.width,
                                                          Item.Info.height,
                                                          1u};
                        SDL_UploadToGPUTexture(Copy, &Source, &Target, false);
                    }
                }
            }
            SDL_EndGPUCopyPass(Copy);

            bool Success = false;
            if (Batch.front().Info.format == SDL_GPU_TEXTUREFORMAT_R8_UINT)
            {
                Success = SDL_SubmitGPUCommandBuffer(Commands);
            }
            else
            {
                // Static Vulkan FDM maps may be read by the driver on the CPU at vkCmdBeginRenderPass,
                // so wait once on the prewarm batch fence before the map is bound.
                SDL_GPUFence* Fence = SDL_SubmitGPUCommandBufferAndAcquireFence(Commands);
                if (Fence)
                {
                    Success = SDL_WaitForGPUFences(Device, true, &Fence, 1u);
                    SDL_ReleaseGPUFence(Device, Fence);
                }
            }
            SDL_ReleaseGPUTransferBuffer(Device, Staging);
            return Success;
        }

        [[nodiscard]] float RrmAxisRate(VrFoveationLevel Level, float Delta)
        {
            if (Level == VrFoveationLevel::Off || !ValidStaticVrFoveationLevel(Level))
            {
                return 1.0f;
            }
            const float AbsDelta = std::abs(Delta);
            const float Inner =
                Level == VrFoveationLevel::Low ? 0.82f : (Level == VrFoveationLevel::Medium ? 0.64f : 0.32f);
            const float Outer =
                Level == VrFoveationLevel::Low ? 1.22f : (Level == VrFoveationLevel::Medium ? 1.00f : 0.64f);
            return AbsDelta < Inner ? 1.0f : (AbsDelta < Outer ? 0.5f : 0.25f);
        }

        [[nodiscard]] bool BuildRrmLayerUnpackPlan(SDL_GPUDevice* Device, SDL_GPURasterizationRateMap* Map,
                                                   Uint32 Layer, glm::uvec2 ScreenExtent, VrRrmLayerUnpackPlan& Plan)
        {
            Uint32 PhysW = 0;
            Uint32 PhysH = 0;
            if (!SDL_GetGPURasterizationRateMapPhysicalSize(Device, Map, Layer, &PhysW, &PhysH) || !PhysW || !PhysH)
            {
                return false;
            }
            Plan = {};
            Plan.PhysicalWidth = PhysW;
            Plan.PhysicalHeight = PhysH;
            Plan.Compressed = PhysW < ScreenExtent.x || PhysH < ScreenExtent.y;
            if (!Plan.Compressed)
            {
                Plan.XSegments.push_back({0u, ScreenExtent.x, 0.0f, static_cast<float>(ScreenExtent.x)});
                Plan.YSegments.push_back({0u, ScreenExtent.y, 0.0f, static_cast<float>(ScreenExtent.y)});
                return true;
            }

            const float MinPhysX = 0.5f;
            const float MaxPhysX = std::max(0.5f, static_cast<float>(PhysW) - 0.5f);
            std::vector<float> PhysX(ScreenExtent.x);
            for (Uint32 X = 0; X < ScreenExtent.x; ++X)
            {
                float OutX = 0.0f;
                float IgnoredY = 0.0f;
                if (!SDL_MapGPURasterizationRateCoordinates(Device, Map, Layer, true, static_cast<float>(X) + 0.5f,
                                                            0.5f, &OutX, &IgnoredY))
                {
                    return false;
                }
                PhysX[X] = std::clamp(OutX, MinPhysX, MaxPhysX);
            }

            const float MinPhysY = 0.5f;
            const float MaxPhysY = std::max(0.5f, static_cast<float>(PhysH) - 0.5f);
            std::vector<float> PhysY(ScreenExtent.y);
            for (Uint32 Y = 0; Y < ScreenExtent.y; ++Y)
            {
                float IgnoredX = 0.0f;
                float OutY = 0.0f;
                if (!SDL_MapGPURasterizationRateCoordinates(Device, Map, Layer, true, 0.5f,
                                                            static_cast<float>(Y) + 0.5f, &IgnoredX, &OutY))
                {
                    return false;
                }
                PhysY[Y] = std::clamp(OutY, MinPhysY, MaxPhysY);
            }

            Plan.XSegments = BuildVrRrmAxisSegments(PhysX, MinPhysX, MaxPhysX);
            Plan.YSegments = BuildVrRrmAxisSegments(PhysY, MinPhysY, MaxPhysY);
            return !Plan.XSegments.empty() && !Plan.YSegments.empty();
        }
    } // namespace

    unsigned VrFoveationFragmentSize(VrFoveationLevel Level, glm::vec2 DeltaFromOpticalAxis)
    {
        if (Level == VrFoveationLevel::Off || !ValidStaticVrFoveationLevel(Level))
        {
            return 1u;
        }
        const float RadiusSquared =
            DeltaFromOpticalAxis.x * DeltaFromOpticalAxis.x + DeltaFromOpticalAxis.y * DeltaFromOpticalAxis.y;
        const float Inner =
            Level == VrFoveationLevel::Low ? 0.82f : (Level == VrFoveationLevel::Medium ? 0.64f : 0.32f);
        const float Outer =
            Level == VrFoveationLevel::Low ? 1.22f : (Level == VrFoveationLevel::Medium ? 1.00f : 0.64f);
        return RadiusSquared < Inner * Inner ? 1u : (RadiusSquared < Outer * Outer ? 2u : 4u);
    }

    std::optional<VrFoveationEyeProjection> ProjectVrFoveationEye(glm::vec4 Tangents, glm::uvec2 SceneExtent,
                                                                  glm::uvec2 TileExtent)
    {
        const float Width = Tangents.y - Tangents.x;
        const float Height = Tangents.w - Tangents.z;
        if (!SceneExtent.x || !SceneExtent.y || !TileExtent.x || !TileExtent.y || !std::isfinite(Width) ||
            !std::isfinite(Height) || Width == 0.0f || Height == 0.0f)
        {
            return std::nullopt;
        }
        const glm::vec2 Axis(-Tangents.x / Width, Tangents.w / Height);
        const glm::vec2 TilesPerEye = glm::vec2(SceneExtent) / glm::vec2(TileExtent);
        VrFoveationEyeProjection Projection;
        Projection.OpticalAxisInTiles = glm::round(glm::clamp(Axis, glm::vec2(0.0f), glm::vec2(1.0f)) * TilesPerEye);
        Projection.TileStep = 2.0f / TilesPerEye;
        if (Height < 0.0f)
        {
            Projection.TileStep.y *= -1.0f;
        }
        return Projection;
    }

    unsigned VrFoveationTileFragmentSize(VrFoveationLevel Level, glm::uvec2 Tile,
                                         std::span<const VrFoveationEyeProjection> Eyes)
    {
        // Measure to the nearest tile edge so any tile overlapping the optical axis stays full density.
        const glm::vec2 TileCenter = glm::vec2(Tile) + 0.5f;
        unsigned Size = 4u;
        for (const auto& Eye : Eyes)
        {
            const glm::vec2 ToCenter = TileCenter - Eye.OpticalAxisInTiles;
            const glm::vec2 ToEdge = glm::sign(ToCenter) * glm::max(glm::abs(ToCenter) - 0.5f, 0.0f);
            Size = std::min(Size, VrFoveationFragmentSize(Level, ToEdge * Eye.TileStep));
        }
        return Size;
    }

    Uint8 VrFoveationRateCode(Uint16 SupportedRates, unsigned DesiredSize)
    {
        if (DesiredSize <= 1u)
        {
            return 0u;
        }
        int Best = std::numeric_limits<int>::max();
        Uint8 Selected = 0u;
        for (Uint8 Code = 1u; Code < 16u; ++Code)
        {
            if ((SupportedRates & (1u << Code)) == 0u)
            {
                continue;
            }
            const int X = Code >> 2;
            const int Y = Code & 3;
            const int TargetSum = DesiredSize == 2u ? 2 : 4;
            const int Score = 8 * std::abs(X + Y - TargetSum) + std::abs(X - Y);
            if (Score < Best)
            {
                Best = Score;
                Selected = Code;
            }
        }
        return Selected;
    }

    bool VrFoveationCapabilitiesSupportSamples(const SDL_GPUFoveationCapabilities& Caps, SDL_GPUSampleCount Samples)
    {
        if (Caps.method == SDL_GPU_FOVEATIONMETHOD_RASTERIZATION_RATE_MAP)
        {
            return Caps.tile_width > 0u && Caps.tile_height > 0u && Caps.max_layers >= 1u &&
                   static_cast<Uint32>(Samples) < SDL_arraysize(Caps.rate_mask);
        }
        if ((Caps.method != SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP &&
             Caps.method != SDL_GPU_FOVEATIONMETHOD_SHADING_RATE_IMAGE) ||
            !Caps.tile_width || !Caps.tile_height || static_cast<Uint32>(Samples) >= SDL_arraysize(Caps.rate_mask))
        {
            return false;
        }
        const Uint16 Supported = Caps.rate_mask[Samples];
        return (Supported & 1u) != 0u && (Supported & ~1u) != 0u;
    }

    bool SupportsVrFoveation(SDL_GPUDevice* Device, SDL_GPUSampleCount Samples)
    {
        SDL_GPUFoveationCapabilities Caps{};
        return Device && SDL_GetGPUFoveationCapabilities(Device, &Caps) &&
               VrFoveationCapabilitiesSupportSamples(Caps, Samples);
    }

    VrFoveationSelection SelectVrFoveationSource(bool FoveationEnabled, bool Multiview, bool LayeredTarget,
                                                 bool SupportsLayeredMap, glm::uvec2 SceneExtent,
                                                 glm::uvec2 SwapchainExtent, SDL_GPUTexture* NativeTexture,
                                                 bool NativeFallbackForced, SDL_GPUFoveationMethod Method)
    {
        if (!FoveationEnabled)
        {
            return {VrFoveationSource::None, nullptr};
        }
        if (Method == SDL_GPU_FOVEATIONMETHOD_RASTERIZATION_RATE_MAP)
        {
            return {VrFoveationSource::RasterizationRateMap, nullptr};
        }
        if (NativeTexture != nullptr && !NativeFallbackForced)
        {
            const bool ExtentMatches = SceneExtent.x > 0u && SceneExtent.y > 0u && SceneExtent == SwapchainExtent;
            const bool LayoutCompatible = Multiview ? (LayeredTarget && SupportsLayeredMap) : !LayeredTarget;
            if (ExtentMatches && LayoutCompatible)
            {
                return {VrFoveationSource::NativeSwapchain, NativeTexture};
            }
        }
        return {VrFoveationSource::AppDensityMap, nullptr};
    }

    std::optional<VrRrmRateProfile> BuildVrRrmRateProfile(VrFoveationLevel Level, glm::vec4 Tangents,
                                                          glm::uvec2 ScreenExtent, glm::uvec2 Granularity)
    {
        const float Width = Tangents.y - Tangents.x;
        const float Height = Tangents.w - Tangents.z;
        if (!ValidStaticVrFoveationLevel(Level) || !ScreenExtent.x || !ScreenExtent.y || !Granularity.x ||
            !Granularity.y || !std::isfinite(Width) || !std::isfinite(Height) || Width == 0.0f || Height == 0.0f)
        {
            return std::nullopt;
        }
        if (Level == VrFoveationLevel::Off)
        {
            return VrRrmRateProfile{{1.0f}, {1.0f}};
        }

        const glm::vec2 Axis =
            glm::clamp(glm::vec2(-Tangents.x / Width, Tangents.w / Height), glm::vec2(0.0f), glm::vec2(1.0f));
        const float YSign = Height < 0.0f ? -1.0f : 1.0f;
        const Uint32 XSamples = std::clamp(ScreenExtent.x / std::max(Granularity.x, 1u), 1u, 16u);
        const Uint32 YSamples = std::clamp(ScreenExtent.y / std::max(Granularity.y, 1u), 1u, 16u);
        VrRrmRateProfile Profile;
        Profile.Horizontal.resize(XSamples, 1.0f);
        Profile.Vertical.resize(YSamples, 1.0f);

        const auto FillAxis = [](std::vector<float>& Rates, float AxisCoord, float AxisSign, VrFoveationLevel Lvl)
        {
            const float Count = static_cast<float>(Rates.size());
            const float HalfZone = 0.5f / Count;
            for (std::size_t Index = 0; Index < Rates.size(); ++Index)
            {
                const float Center = (static_cast<float>(Index) + 0.5f) / Count;
                const float ToCenter = Center - AxisCoord;
                const float ToEdge = std::copysign(std::max(std::abs(ToCenter) - HalfZone, 0.0f), ToCenter);
                Rates[Index] = RrmAxisRate(Lvl, ToEdge * 2.0f * AxisSign);
            }
        };
        FillAxis(Profile.Horizontal, Axis.x, 1.0f, Level);
        FillAxis(Profile.Vertical, Axis.y, YSign, Level);
        return Profile;
    }

    std::vector<VrRrmAxisSegment> BuildVrRrmAxisSegments(std::span<const float> PhysicalCenters, float MinPhysical,
                                                         float MaxPhysical, float Tolerance)
    {
        std::vector<VrRrmAxisSegment> Segments;
        const std::size_t Count = PhysicalCenters.size();
        if (Count == 0u)
        {
            return Segments;
        }
        const float Eps = std::max(Tolerance, 1.0e-5f);
        std::size_t Start = 0;
        while (Start < Count)
        {
            const float Anchor = std::clamp(PhysicalCenters[Start], MinPhysical, MaxPhysical);
            std::size_t End = Start + 1u;
            float MinSlope = -std::numeric_limits<float>::infinity();
            float MaxSlope = std::numeric_limits<float>::infinity();
            while (End < Count)
            {
                const float Dx = static_cast<float>(End - Start);
                const float Target = std::clamp(PhysicalCenters[End], MinPhysical, MaxPhysical);
                const float Lo = std::max((Target - Eps - Anchor) / Dx, (MinPhysical - Anchor) / Dx);
                const float Hi = std::min((Target + Eps - Anchor) / Dx, (MaxPhysical - Anchor) / Dx);
                const float NextMin = std::max(MinSlope, Lo);
                const float NextMax = std::min(MaxSlope, Hi);
                if (NextMin > NextMax)
                {
                    break;
                }
                MinSlope = NextMin;
                MaxSlope = NextMax;
                ++End;
            }
            const Uint32 Length = static_cast<Uint32>(End - Start);
            if (Length == 1u)
            {
                Segments.push_back({static_cast<Uint32>(Start), static_cast<Uint32>(End), Anchor, Anchor});
            }
            else
            {
                const float Slope = 0.5f * (MinSlope + MaxSlope);
                const float PhysStart = Anchor - 0.5f * Slope;
                const float PhysEnd = PhysStart + Slope * static_cast<float>(Length);
                Segments.push_back({static_cast<Uint32>(Start), static_cast<Uint32>(End), PhysStart, PhysEnd});
            }
            Start = End;
        }
        return Segments;
    }

    bool VrDynamicFoveation::Configure(bool Enabled, VrFoveationLevel Ceiling)
    {
        const VrFoveationLevel ClampedCeiling =
            Ceiling == VrFoveationLevel::Auto ? VrFoveationLevel::High : std::min(Ceiling, VrFoveationLevel::High);
        const bool NextActive = Enabled && ClampedCeiling != VrFoveationLevel::Off;
        if (Active_ == NextActive && Ceiling_ == ClampedCeiling)
        {
            return false;
        }
        Active_ = NextActive;
        Ceiling_ = ClampedCeiling;
        // Start at Low so peripheral clarity stays high until GPU pressure justifies stepping up.
        Level_ = Active_ ? std::min(Ceiling_, VrFoveationLevel::Low) : Ceiling_;
        Pressure_ = 0;
        MissingMs_ = 0.0;
        return true;
    }

    bool VrDynamicFoveation::Update(std::optional<double> GpuMs, double CpuMs, double PeriodMs)
    {
        if (!Active_ || !std::isfinite(PeriodMs) || !(PeriodMs > 0.0))
        {
            return false;
        }
        const VrFoveationLevel Previous = Level_;
        if (!GpuMs || !std::isfinite(*GpuMs) || !(*GpuMs > 0.0) || !std::isfinite(CpuMs) || CpuMs < 0.0)
        {
            MissingMs_ += PeriodMs;
            if (MissingMs_ >= 500.0)
            {
                Level_ = Ceiling_;
                Pressure_ = 0;
            }
        }
        else
        {
            MissingMs_ = 0.0;
            const double BudgetMs = 0.90 * PeriodMs;
            if (*GpuMs > BudgetMs && *GpuMs >= CpuMs && CanIncrease())
            {
                Pressure_ = std::max(Pressure_, 0) + 1;
            }
            else if (*GpuMs < 0.78 * BudgetMs && CpuMs < BudgetMs && Level_ != VrFoveationLevel::Off)
            {
                Pressure_ = std::min(Pressure_, 0) - 1;
            }
            else
            {
                Pressure_ = 0;
            }

            if (Pressure_ >= 4 || Pressure_ <= -72)
            {
                Level_ = static_cast<VrFoveationLevel>(static_cast<int>(Level_) + (Pressure_ > 0 ? 1 : -1));
                Pressure_ = 0;
            }
        }
        return Previous != Level_;
    }

    VrFoveationMap::~VrFoveationMap()
    {
        Reset();
    }

    void VrFoveationMap::ReleaseEntry(CachedExtent& Entry)
    {
        if (!Device_)
        {
            Entry.Levels.fill(nullptr);
            return;
        }
        for (SDL_GPUTexture*& Texture : Entry.Levels)
        {
            if (Texture)
            {
                SDL_ReleaseGPUTexture(Device_, Texture);
                Texture = nullptr;
            }
        }
    }

    void VrFoveationMap::Reset()
    {
        for (auto& Entry : Entries_)
        {
            ReleaseEntry(Entry);
        }
        Entries_.clear();
        ActiveTexture_ = nullptr;
        Device_ = nullptr;
        Samples_ = SDL_GPU_SAMPLECOUNT_1;
        ActiveEntry_ = 0;
        ActiveLevel_ = VrFoveationLevel::Off;
        UseCounter_ = 0;
    }

    std::optional<std::size_t> VrFoveationMap::FindEntry(glm::uvec2 Extent,
                                                         const std::array<VrFoveationEyeProjection, 2>& Projections,
                                                         std::size_t EyeCount) const
    {
        for (std::size_t Index = 0; Index < Entries_.size(); ++Index)
        {
            const auto& Entry = Entries_[Index];
            if (Entry.Extent == Extent && Entry.EyeCount == EyeCount && Entry.Eyes == Projections)
            {
                return Index;
            }
        }
        return std::nullopt;
    }

    void VrFoveationMap::EvictOldestIfFull()
    {
        if (Entries_.size() < MaxCachedExtents)
        {
            return;
        }
        std::size_t Victim = Entries_.size();
        std::uint64_t Oldest = std::numeric_limits<std::uint64_t>::max();
        for (std::size_t Index = 0; Index < Entries_.size(); ++Index)
        {
            if (ActiveTexture_ && Index == ActiveEntry_)
            {
                continue;
            }
            if (Entries_[Index].LastUsed < Oldest)
            {
                Oldest = Entries_[Index].LastUsed;
                Victim = Index;
            }
        }
        if (Victim >= Entries_.size())
        {
            return;
        }
        ReleaseEntry(Entries_[Victim]);
        Entries_.erase(Entries_.begin() + static_cast<std::ptrdiff_t>(Victim));
        if (ActiveTexture_ && ActiveEntry_ > Victim)
        {
            --ActiveEntry_;
        }
    }

    bool VrFoveationMap::Prewarm(SDL_GPUDevice* Device, std::span<const glm::uvec2> Extents,
                                 std::span<const glm::vec4> EyeTangents, SDL_GPUSampleCount Samples)
    {
        SDL_GPUFoveationCapabilities Caps{};
        if (!Device || !SDL_GetGPUFoveationCapabilities(Device, &Caps) ||
            !VrFoveationCapabilitiesSupportSamples(Caps, Samples) ||
            Caps.method == SDL_GPU_FOVEATIONMETHOD_RASTERIZATION_RATE_MAP || EyeTangents.empty() ||
            EyeTangents.size() > 2u)
        {
            return SDL_SetError("Invalid VR foveation map configuration");
        }
        if (Device_ != Device || Samples_ != Samples)
        {
            Reset();
            Device_ = Device;
            Samples_ = Samples;
        }

        const glm::uvec2 Tile(Caps.tile_width, Caps.tile_height);
        std::vector<FoveationBatchUpload> Batch;
        const auto ReleaseBatch = [&]()
        {
            for (auto& Item : Batch)
            {
                for (SDL_GPUTexture*& Tex : Item.Textures)
                {
                    if (Tex)
                    {
                        SDL_ReleaseGPUTexture(Device, Tex);
                        Tex = nullptr;
                    }
                }
            }
        };

        for (const glm::uvec2 Extent : Extents)
        {
            if (!Extent.x || !Extent.y || Extent.x > MaxFoveationExtent || Extent.y > MaxFoveationExtent)
            {
                continue;
            }
            std::array<VrFoveationEyeProjection, 2> Projections{};
            bool Valid = true;
            for (std::size_t Eye = 0; Eye < EyeTangents.size(); ++Eye)
            {
                const auto Projection = ProjectVrFoveationEye(EyeTangents[Eye], Extent, Tile);
                if (!Projection)
                {
                    Valid = false;
                    break;
                }
                Projections[Eye] = *Projection;
            }
            if (!Valid || FindEntry(Extent, Projections, EyeTangents.size()).has_value())
            {
                continue;
            }
            const bool Duplicate = std::any_of(Batch.begin(), Batch.end(), [&](const FoveationBatchUpload& Existing)
                                               { return Existing.Extent == Extent; });
            if (Duplicate)
            {
                continue;
            }

            FoveationBatchUpload Item;
            Item.Extent = Extent;
            Item.Projections = Projections;
            Item.EyeCount = EyeTangents.size();
            const glm::uvec2 Grid = (Extent - 1u) / Tile + 1u;
            Item.Info.layer_count_or_depth = Caps.supports_layered_map ? static_cast<Uint32>(EyeTangents.size()) : 1u;
            Item.Info.type =
                Item.Info.layer_count_or_depth == 1u ? SDL_GPU_TEXTURETYPE_2D : SDL_GPU_TEXTURETYPE_2D_ARRAY;
            Item.Info.format = Caps.map_format;
            Item.Info.usage = SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP;
            Item.Info.width = Grid.x;
            Item.Info.height = Grid.y;
            Item.Info.num_levels = 1u;
            Item.Info.sample_count = SDL_GPU_SAMPLECOUNT_1;
            for (SDL_GPUTexture*& Candidate : Item.Textures)
            {
                Candidate = SDL_CreateGPUTexture(Device, &Item.Info);
                if (!Candidate)
                {
                    for (SDL_GPUTexture*& Partial : Item.Textures)
                    {
                        if (Partial)
                        {
                            SDL_ReleaseGPUTexture(Device, Partial);
                            Partial = nullptr;
                        }
                    }
                    ReleaseBatch();
                    return false;
                }
            }
            Batch.push_back(Item);
            if (Entries_.size() + Batch.size() >= MaxCachedExtents)
            {
                break;
            }
        }
        if (Batch.empty())
        {
            return true;
        }
        if (!UploadFoveationBatch(Device, Batch, Caps.rate_mask[Samples]))
        {
            ReleaseBatch();
            return false;
        }
        for (const auto& Item : Batch)
        {
            EvictOldestIfFull();
            CachedExtent Entry;
            Entry.Extent = Item.Extent;
            Entry.Eyes = Item.Projections;
            Entry.EyeCount = Item.EyeCount;
            Entry.Levels = Item.Textures;
            Entry.LastUsed = ++UseCounter_;
            Entries_.push_back(Entry);
        }
        return true;
    }

    bool VrFoveationMap::Prepare(SDL_GPUDevice* Device, glm::uvec2 SceneExtent, std::span<const glm::vec4> EyeTangents,
                                 SDL_GPUSampleCount Samples, VrFoveationLevel Level)
    {
        SDL_GPUFoveationCapabilities Caps{};
        if (!Device || !SDL_GetGPUFoveationCapabilities(Device, &Caps) ||
            !VrFoveationCapabilitiesSupportSamples(Caps, Samples) ||
            Caps.method == SDL_GPU_FOVEATIONMETHOD_RASTERIZATION_RATE_MAP || !ValidStaticVrFoveationLevel(Level) ||
            !SceneExtent.x || !SceneExtent.y || SceneExtent.x > MaxFoveationExtent ||
            SceneExtent.y > MaxFoveationExtent || EyeTangents.empty() || EyeTangents.size() > 2u)
        {
            return SDL_SetError("Invalid VR foveation map parameters");
        }
        if (Device_ != Device || Samples_ != Samples)
        {
            Reset();
            Device_ = Device;
            Samples_ = Samples;
        }

        const glm::uvec2 Tile(Caps.tile_width, Caps.tile_height);
        std::array<VrFoveationEyeProjection, 2> Projections{};
        for (std::size_t Eye = 0; Eye < EyeTangents.size(); ++Eye)
        {
            const auto Projection = ProjectVrFoveationEye(EyeTangents[Eye], SceneExtent, Tile);
            if (!Projection)
            {
                return SDL_SetError("Invalid optical axis for VR foveation map");
            }
            Projections[Eye] = *Projection;
        }

        auto Found = FindEntry(SceneExtent, Projections, EyeTangents.size());
        if (!Found)
        {
            const std::array<glm::uvec2, 1> Single{SceneExtent};
            if (!Prewarm(Device, Single, EyeTangents, Samples))
            {
                return false;
            }
            Found = FindEntry(SceneExtent, Projections, EyeTangents.size());
            if (!Found)
            {
                return SDL_SetError("Unable to locate prewarmed VR foveation map");
            }
        }

        const std::size_t EntryIndex = *Found;
        Entries_[EntryIndex].LastUsed = ++UseCounter_;
        SDL_GPUTexture* Selected = Entries_[EntryIndex].Levels[static_cast<std::size_t>(Level)];
        if (!Selected)
        {
            return SDL_SetError("Cached VR foveation map level is missing");
        }
        ActiveEntry_ = EntryIndex;
        ActiveLevel_ = Level;
        ActiveTexture_ = Selected;
        return true;
    }

    VrRasterizationRateMap::~VrRasterizationRateMap()
    {
        Reset();
    }

    void VrRasterizationRateMap::ReleaseEntry(CachedExtent& Entry)
    {
        if (!Device_)
        {
            for (auto& Cached : Entry.Levels)
            {
                Cached = {};
            }
            return;
        }
        for (auto& Cached : Entry.Levels)
        {
            if (Cached.Map)
            {
                SDL_ReleaseGPURasterizationRateMap(Device_, Cached.Map);
            }
            Cached = {};
        }
    }

    void VrRasterizationRateMap::Reset()
    {
        for (auto& Entry : Entries_)
        {
            ReleaseEntry(Entry);
        }
        Entries_.clear();
        Device_ = nullptr;
        ActiveEntry_ = 0;
        ActiveLevel_ = VrFoveationLevel::Off;
        HasActive_ = false;
        UseCounter_ = 0;
    }

    std::optional<std::size_t> VrRasterizationRateMap::FindEntry(
        glm::uvec2 Extent, const std::array<VrFoveationEyeProjection, 2>& Projections, std::size_t EyeCount) const
    {
        for (std::size_t Index = 0; Index < Entries_.size(); ++Index)
        {
            const auto& Entry = Entries_[Index];
            if (Entry.Extent == Extent && Entry.EyeCount == EyeCount && Entry.Eyes == Projections)
            {
                return Index;
            }
        }
        return std::nullopt;
    }

    void VrRasterizationRateMap::EvictOldestIfFull()
    {
        if (Entries_.size() < MaxCachedExtents)
        {
            return;
        }
        std::size_t Victim = Entries_.size();
        std::uint64_t Oldest = std::numeric_limits<std::uint64_t>::max();
        for (std::size_t Index = 0; Index < Entries_.size(); ++Index)
        {
            if (HasActive_ && Index == ActiveEntry_)
            {
                continue;
            }
            if (Entries_[Index].LastUsed < Oldest)
            {
                Oldest = Entries_[Index].LastUsed;
                Victim = Index;
            }
        }
        if (Victim >= Entries_.size())
        {
            return;
        }
        ReleaseEntry(Entries_[Victim]);
        Entries_.erase(Entries_.begin() + static_cast<std::ptrdiff_t>(Victim));
        if (HasActive_ && ActiveEntry_ > Victim)
        {
            --ActiveEntry_;
        }
    }

    bool VrRasterizationRateMap::Prepare(SDL_GPUDevice* Device, glm::uvec2 SceneExtent,
                                         std::span<const glm::vec4> EyeTangents, VrFoveationLevel Level)
    {
        SDL_GPUFoveationCapabilities Caps{};
        if (!Device || !SDL_GetGPUFoveationCapabilities(Device, &Caps) ||
            Caps.method != SDL_GPU_FOVEATIONMETHOD_RASTERIZATION_RATE_MAP || !Caps.tile_width || !Caps.tile_height ||
            !ValidStaticVrFoveationLevel(Level) || !SceneExtent.x || !SceneExtent.y ||
            SceneExtent.x > MaxFoveationExtent || SceneExtent.y > MaxFoveationExtent || EyeTangents.empty() ||
            EyeTangents.size() > 2u || EyeTangents.size() > Caps.max_layers)
        {
            return SDL_SetError("Invalid Metal rasterization rate map configuration");
        }
        if (Device_ != Device)
        {
            Reset();
            Device_ = Device;
        }

        const glm::uvec2 Granularity(Caps.tile_width, Caps.tile_height);
        std::array<VrFoveationEyeProjection, 2> Projections{};
        for (std::size_t Eye = 0; Eye < EyeTangents.size(); ++Eye)
        {
            const auto Projection = ProjectVrFoveationEye(EyeTangents[Eye], SceneExtent, Granularity);
            if (!Projection)
            {
                return SDL_SetError("Invalid optical axis for Metal rasterization rate map");
            }
            Projections[Eye] = *Projection;
        }

        auto Found = FindEntry(SceneExtent, Projections, EyeTangents.size());
        if (!Found)
        {
            EvictOldestIfFull();
            CachedExtent Entry;
            Entry.Extent = SceneExtent;
            Entry.Eyes = Projections;
            Entry.EyeCount = EyeTangents.size();
            Entry.LastUsed = ++UseCounter_;
            Entries_.push_back(std::move(Entry));
            Found = Entries_.size() - 1u;
        }

        const std::size_t EntryIndex = *Found;
        auto& Entry = Entries_[EntryIndex];
        Entry.LastUsed = ++UseCounter_;
        auto& Cached = Entry.Levels[static_cast<std::size_t>(Level)];
        if (!Cached.Map)
        {
            std::array<VrRrmRateProfile, 2> Profiles{};
            std::array<SDL_GPURasterizationRateLayerInfo, 2> LayerInfos{};
            for (std::size_t Eye = 0; Eye < EyeTangents.size(); ++Eye)
            {
                auto Profile = BuildVrRrmRateProfile(Level, EyeTangents[Eye], SceneExtent, Granularity);
                if (!Profile)
                {
                    return SDL_SetError("Cannot build Metal rasterization rate profile");
                }
                Profiles[Eye] = std::move(*Profile);
                LayerInfos[Eye].horizontal_rates = Profiles[Eye].Horizontal.data();
                LayerInfos[Eye].num_horizontal_rates = static_cast<Uint32>(Profiles[Eye].Horizontal.size());
                LayerInfos[Eye].vertical_rates = Profiles[Eye].Vertical.data();
                LayerInfos[Eye].num_vertical_rates = static_cast<Uint32>(Profiles[Eye].Vertical.size());
            }

            SDL_GPURasterizationRateMapCreateInfo CreateInfo{};
            CreateInfo.screen_width = SceneExtent.x;
            CreateInfo.screen_height = SceneExtent.y;
            CreateInfo.layers = LayerInfos.data();
            CreateInfo.num_layers = static_cast<Uint32>(EyeTangents.size());
            SDL_GPURasterizationRateMap* Candidate = SDL_CreateGPURasterizationRateMap(Device, &CreateInfo);
            if (!Candidate)
            {
                return false;
            }

            std::array<VrRrmLayerUnpackPlan, 2> Plans{};
            for (Uint32 Layer = 0; Layer < CreateInfo.num_layers; ++Layer)
            {
                if (!BuildRrmLayerUnpackPlan(Device, Candidate, Layer, SceneExtent, Plans[Layer]))
                {
                    SDL_ReleaseGPURasterizationRateMap(Device, Candidate);
                    return false;
                }
            }
            std::size_t ParamSize = 0;
            std::size_t ParamAlign = 0;
            if (!SDL_GetGPURasterizationRateMapParameterData(Device, Candidate, nullptr, &ParamSize, &ParamAlign))
            {
                SDL_ReleaseGPURasterizationRateMap(Device, Candidate);
                return false;
            }

            Cached.Map = Candidate;
            Cached.Layers = std::move(Plans);
            Cached.LayerCount = EyeTangents.size();
            Cached.ParameterBytes = ParamSize;
        }

        ActiveEntry_ = EntryIndex;
        ActiveLevel_ = Level;
        HasActive_ = true;
        return true;
    }

    SDL_GPURasterizationRateMap* VrRasterizationRateMap::Handle() const
    {
        if (!HasActive_ || ActiveEntry_ >= Entries_.size())
        {
            return nullptr;
        }
        return Entries_[ActiveEntry_].Levels[static_cast<std::size_t>(ActiveLevel_)].Map;
    }

    bool VrRasterizationRateMap::Compressed() const
    {
        if (!HasActive_ || ActiveEntry_ >= Entries_.size())
        {
            return false;
        }
        const auto& Cached = Entries_[ActiveEntry_].Levels[static_cast<std::size_t>(ActiveLevel_)];
        for (std::size_t Layer = 0; Layer < Cached.LayerCount; ++Layer)
        {
            if (Cached.Layers[Layer].Compressed)
            {
                return true;
            }
        }
        return false;
    }

    const VrRrmLayerUnpackPlan& VrRasterizationRateMap::LayerPlan(std::size_t Layer) const
    {
        static const VrRrmLayerUnpackPlan EmptyPlan{};
        if (!HasActive_ || ActiveEntry_ >= Entries_.size())
        {
            return EmptyPlan;
        }
        const auto& Cached = Entries_[ActiveEntry_].Levels[static_cast<std::size_t>(ActiveLevel_)];
        if (Cached.LayerCount == 0u)
        {
            return EmptyPlan;
        }
        return Cached.Layers[std::min(Layer, Cached.LayerCount - 1u)];
    }

    std::size_t VrRasterizationRateMap::ParameterDataBytes() const
    {
        if (!HasActive_ || ActiveEntry_ >= Entries_.size())
        {
            return 0u;
        }
        return Entries_[ActiveEntry_].Levels[static_cast<std::size_t>(ActiveLevel_)].ParameterBytes;
    }
} // namespace dbc
