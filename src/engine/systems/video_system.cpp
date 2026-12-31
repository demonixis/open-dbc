#include "video_system.hpp"
#include "engine_kernel.hpp"
#include "image_store.hpp"
#include "log.hpp"
#include "sprite_system.hpp"
#include "video_decoder.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace dbc
{
    namespace
    {
        // The Classic help limits LOAD ANIMATION to numbers 1 to 32.
        constexpr int KMaximumAnimationNumber = 32;

        uint32_t ReadLe32(const uint8_t* Data)
        {
            return static_cast<uint32_t>(Data[0]) | (static_cast<uint32_t>(Data[1]) << 8u) |
                   (static_cast<uint32_t>(Data[2]) << 16u) | (static_cast<uint32_t>(Data[3]) << 24u);
        }

        bool ReadAviHeaderDimensions(const std::string& Path, int& OutWidth, int& OutHeight)
        {
            SDL_IOStream* Io = SDL_IOFromFile(Path.c_str(), "rb");
            if (!Io)
                return false;
            constexpr size_t MaxProbeBytes = 64u * 1024u;
            std::array<uint8_t, 12> RiffHeader{};
            if (SDL_ReadIO(Io, RiffHeader.data(), RiffHeader.size()) != RiffHeader.size() ||
                std::memcmp(RiffHeader.data(), "RIFF", 4) != 0 || std::memcmp(RiffHeader.data() + 8, "AVI ", 4) != 0)
            {
                SDL_CloseIO(Io);
                return false;
            }
            const Sint64 StreamSize = SDL_GetIOSize(Io);
            const size_t BufferSize = StreamSize > 12 ? std::min<size_t>(static_cast<size_t>(StreamSize), MaxProbeBytes)
                                                      : MaxProbeBytes;
            std::vector<uint8_t> Data(BufferSize);
            std::memcpy(Data.data(), RiffHeader.data(), RiffHeader.size());
            const size_t TailRead =
                BufferSize > 12u ? SDL_ReadIO(Io, Data.data() + 12u, BufferSize - 12u) : static_cast<size_t>(0);
            SDL_CloseIO(Io);
            const size_t TotalBytes = 12u + TailRead;
            const uint64_t RiffLimit =
                std::min<uint64_t>(TotalBytes, static_cast<uint64_t>(ReadLe32(Data.data() + 4u)) + 8u);

            size_t Pos = 12u;
            while (Pos + 8u <= RiffLimit)
            {
                const uint32_t ChunkSize = ReadLe32(Data.data() + Pos + 4u);
                const size_t PayloadStart = Pos + 8u;
                if (std::memcmp(Data.data() + Pos, "LIST", 4) == 0 && ChunkSize >= 4u &&
                    PayloadStart + 4u <= RiffLimit && std::memcmp(Data.data() + PayloadStart, "hdrl", 4) == 0)
                {
                    const size_t ListEnd = static_cast<size_t>(
                        std::min<uint64_t>(RiffLimit, PayloadStart + static_cast<uint64_t>(ChunkSize)));
                    size_t Sub = PayloadStart + 4u;
                    while (Sub + 8u <= ListEnd)
                    {
                        const uint32_t SubSize = ReadLe32(Data.data() + Sub + 4u);
                        const size_t SubPayload = Sub + 8u;
                        if (std::memcmp(Data.data() + Sub, "avih", 4) == 0 && SubSize >= 40u &&
                            SubPayload + 40u <= ListEnd)
                        {
                            const uint32_t Width = ReadLe32(Data.data() + SubPayload + 32u);
                            const uint32_t Height = ReadLe32(Data.data() + SubPayload + 36u);
                            if (Width > 0u && Width <= 16384u && Height > 0u && Height <= 16384u)
                            {
                                OutWidth = static_cast<int>(Width);
                                OutHeight = static_cast<int>(Height);
                                return true;
                            }
                            return false;
                        }
                        const uint64_t PaddedSub = static_cast<uint64_t>(SubSize) + (SubSize & 1u);
                        if (SubPayload + PaddedSub > ListEnd)
                            break;
                        Sub = static_cast<size_t>(SubPayload + PaddedSub);
                    }
                    return false;
                }
                const uint64_t Padded = static_cast<uint64_t>(ChunkSize) + (ChunkSize & 1u);
                if (PayloadStart + Padded > RiffLimit)
                    break;
                Pos = static_cast<size_t>(PayloadStart + Padded);
            }
            return false;
        }
    } // namespace

    VideoSystem::VideoSystem(EngineKernel& Kernel) : Kernel_(Kernel) {}

    VideoSystem::~VideoSystem() = default;

    bool VideoSystem::ValidateAnimationNumber(int AnimationId, std::string* Error)
    {
        if (AnimationId < 1 || AnimationId > KMaximumAnimationNumber)
        {
            if (Error)
                *Error = "Animation number must be between 1 and 32";
            return false;
        }
        return true;
    }

    bool VideoSystem::ValidateArea(const AnimationArea& Area, const char* Command, std::string* Error)
    {
        const auto Positive = [](int First, int Last)
        {
            const auto Extent = static_cast<std::int64_t>(Last) - First;
            return Extent > 0 && Extent <= std::numeric_limits<int>::max();
        };
        if (!Positive(Area.Left, Area.Right) || !Positive(Area.Top, Area.Bottom))
        {
            if (Error)
                *Error = std::string(Command) + " requires an area with a positive width and height";
            return false;
        }
        return true;
    }

    VideoSystem::Animation* VideoSystem::RequireAnimation(int AnimationId, const char* Command, std::string* Error)
    {
        if (!ValidateAnimationNumber(AnimationId, Error))
            return nullptr;
        const auto It = Animations_.find(AnimationId);
        if (It == Animations_.end())
        {
            if (Error)
                *Error = std::string(Command) + " requires existing animation " + std::to_string(AnimationId);
            return nullptr;
        }
        return &It->second;
    }

    const VideoSystem::Animation* VideoSystem::RequireAnimation(int AnimationId, const char* Command,
                                                                std::string* Error) const
    {
        return const_cast<VideoSystem*>(this)->RequireAnimation(AnimationId, Command, Error);
    }

    bool VideoSystem::LoadAnimation(const std::string& Path, int AnimationId, std::string* Error)
    {
        if (!ValidateAnimationNumber(AnimationId, Error))
            return false;
        if (Animations_.contains(AnimationId))
        {
            if (Error)
                *Error = "LOAD ANIMATION cannot replace existing animation " + std::to_string(AnimationId);
            return false;
        }
        SDL_PathInfo Info{};
        if (Path.empty() || !SDL_GetPathInfo(Path.c_str(), &Info) || Info.type != SDL_PATHTYPE_FILE)
        {
            if (Error)
                *Error = "LOAD ANIMATION cannot find '" + Path + "'";
            return false;
        }

        Animation Value;
        std::string Reason;
        Value.Decoder = VideoDecoder::Open(Path, Reason);
        if (Value.Decoder)
        {
            Value.Width = Value.Decoder->Width();
            Value.Height = Value.Decoder->Height();
        }
        else
        {
            // Period AVI codecs are common in Classic programs; they keep running without the video.
            // Parse RIFF avih dimensions when present so ANIMATION WIDTH/HEIGHT and PLACE ANIMATION work.
            (void)ReadAviHeaderDimensions(Path, Value.Width, Value.Height);
            DBC_LOG_WARN("LOAD ANIMATION: animation {} stays inert, '{}' cannot be played: {}", AnimationId, Path,
                         Reason);
        }
        Animations_.emplace(AnimationId, std::move(Value));
        return true;
    }

    bool VideoSystem::DeleteAnimation(int AnimationId, std::string* Error)
    {
        if (!RequireAnimation(AnimationId, "DELETE ANIMATION", Error))
            return false;
        // The last picture stays in its bitmap, as in DarkBASIC.
        Animations_.erase(AnimationId);
        return true;
    }

    bool VideoSystem::PlayAnimation(int AnimationId, bool Loop, std::optional<int> BitmapId,
                                    std::optional<AnimationArea> Area, std::string* Error)
    {
        const char* Command = Loop ? "LOOP ANIMATION" : "PLAY ANIMATION";
        Animation* Value = RequireAnimation(AnimationId, Command, Error);
        if (!Value)
            return false;
        if (Area && !ValidateArea(*Area, Command, Error))
            return false;
        ImageStore& Store = Kernel_.ImageStoreRef();
        const int Target = BitmapId.value_or(Store.CurrentBitmap());
        if (Target < 0 || Target > 32 || (Target > 0 && !Store.GetBitmapSurface(Target)))
        {
            if (Error)
                *Error = std::string(Command) + " requires existing bitmap " + std::to_string(Target);
            return false;
        }

        Value->BitmapId = Target;
        Value->ImageId = 0;
        if (Area)
        {
            Value->X = Area->Left;
            Value->Y = Area->Top;
            Value->Width = Area->Right - Area->Left;
            Value->Height = Area->Bottom - Area->Top;
        }
        Value->Looping = Loop;
        Value->Paused = false;
        Value->Playing = Value->Decoder && Value->Decoder->Start();
        return true;
    }

    bool VideoSystem::PlayAnimationAt(int AnimationId, int X, int Y, std::string* Error)
    {
        Animation* Value = RequireAnimation(AnimationId, "PLAY ANIMATION", Error);
        if (!Value)
            return false;
        if (!PlayAnimation(AnimationId, false, std::nullopt, std::nullopt, Error))
            return false;
        Value->X = X;
        Value->Y = Y;
        return true;
    }

    bool VideoSystem::PlayAnimationToImage(int AnimationId, int ImageId, const AnimationArea& Area, std::string* Error)
    {
        constexpr const char* Command = "PLAY ANIMATION TO IMAGE";
        Animation* Value = RequireAnimation(AnimationId, Command, Error);
        if (!Value || !ValidateArea(Area, Command, Error))
            return false;
        if (ImageId < 1)
        {
            if (Error)
                *Error = std::string(Command) + " requires an image number of 1 or more";
            return false;
        }
        if (Area.Right <= 0 || Area.Bottom <= 0)
        {
            if (Error)
                *Error = std::string(Command) + " requires an area ending at a positive right and bottom";
            return false;
        }
        ImageStore& Store = Kernel_.ImageStoreRef();
        const bool TooSmall = Store.ImageExist(ImageId) != 0 &&
                              (Store.ImageWidth(ImageId) < Area.Right || Store.ImageHeight(ImageId) < Area.Bottom);
        if (TooSmall && !Store.DeleteImage(ImageId, Error))
            return false;
        if (Store.ImageExist(ImageId) == 0)
        {
            SDL_Surface* Blank = SDL_CreateSurface(Area.Right, Area.Bottom, SDL_PIXELFORMAT_RGBA32);
            const bool Stored = Blank && Store.StoreImageFromSurface(ImageId, Blank, Error);
            if (!Blank && Error)
                *Error = std::string(Command) + " cannot make image " + std::to_string(ImageId) + ": " + SDL_GetError();
            SDL_DestroySurface(Blank);
            if (!Stored)
                return false;
        }

        Value->BitmapId = 0;
        Value->ImageId = ImageId;
        Value->X = Area.Left;
        Value->Y = Area.Top;
        Value->Width = Area.Right - Area.Left;
        Value->Height = Area.Bottom - Area.Top;
        Value->Looping = false;
        Value->Paused = false;
        Value->Playing = Value->Decoder && Value->Decoder->Start();
        return true;
    }

    bool VideoSystem::PlaceAnimation(int AnimationId, const AnimationArea& Area, std::string* Error)
    {
        Animation* Value = RequireAnimation(AnimationId, "PLACE ANIMATION", Error);
        if (!Value)
            return false;
        // When an inert video has unknown 0x0 dimensions, tolerate `PLACE ANIMATION id, x, y, x + w, y + h`.
        if (!Value->Decoder && Value->Width == 0 && Value->Height == 0 && Area.Right == Area.Left &&
            Area.Bottom == Area.Top)
        {
            Value->X = Area.Left;
            Value->Y = Area.Top;
            return true;
        }
        if (!ValidateArea(Area, "PLACE ANIMATION", Error))
            return false;
        Value->X = Area.Left;
        Value->Y = Area.Top;
        Value->Width = Area.Right - Area.Left;
        Value->Height = Area.Bottom - Area.Top;
        return true;
    }

    bool VideoSystem::StopAnimation(int AnimationId, std::string* Error)
    {
        Animation* Value = RequireAnimation(AnimationId, "STOP ANIMATION", Error);
        if (!Value)
            return false;
        if (Value->Playing)
            Value->Decoder->Pause();
        Value->Playing = false;
        Value->Paused = false;
        Value->Looping = false;
        return true;
    }

    bool VideoSystem::PauseAnimation(int AnimationId, std::string* Error)
    {
        Animation* Value = RequireAnimation(AnimationId, "PAUSE ANIMATION", Error);
        if (!Value)
            return false;
        if (Value->Playing && !Value->Paused)
        {
            Value->Decoder->Pause();
            Value->Paused = true;
        }
        return true;
    }

    bool VideoSystem::ResumeAnimation(int AnimationId, std::string* Error)
    {
        Animation* Value = RequireAnimation(AnimationId, "RESUME ANIMATION", Error);
        if (!Value)
            return false;
        if (Value->Paused)
        {
            Value->Decoder->Resume();
            Value->Paused = false;
        }
        return true;
    }

    bool VideoSystem::SetAnimationSpeed(int AnimationId, int Speed, std::string* Error)
    {
        Animation* Value = RequireAnimation(AnimationId, "SET ANIMATION SPEED", Error);
        if (!Value)
            return false;
        Value->Speed = Speed;
        if (Value->Decoder)
            Value->Decoder->SetRate(static_cast<float>(std::clamp(Speed, 0, 100)) / 100.0f);
        return true;
    }

    bool VideoSystem::SetAnimationVolume(int AnimationId, int Volume, std::string* Error)
    {
        Animation* Value = RequireAnimation(AnimationId, "SET ANIMATION VOLUME", Error);
        if (!Value)
            return false;
        Value->Volume = Volume;
        // Linear like sound volumes; DBPro maps the percentage to DirectShow decibels instead.
        if (Value->Decoder)
            Value->Decoder->SetVolume(static_cast<float>(std::clamp(Volume, 0, 100)) / 100.0f);
        return true;
    }

    bool VideoSystem::AnimationExist(int& Output, int AnimationId, std::string* Error) const
    {
        if (!ValidateAnimationNumber(AnimationId, Error))
            return false;
        Output = Animations_.contains(AnimationId) ? 1 : 0;
        return true;
    }

    bool VideoSystem::AnimationPlaying(int& Output, int AnimationId, std::string* Error) const
    {
        const Animation* Value = RequireAnimation(AnimationId, "ANIMATION PLAYING", Error);
        if (!Value)
            return false;
        Output = Value->Playing && !Value->Paused ? 1 : 0;
        return true;
    }

    bool VideoSystem::AnimationPaused(int& Output, int AnimationId, std::string* Error) const
    {
        const Animation* Value = RequireAnimation(AnimationId, "ANIMATION PAUSED", Error);
        if (!Value)
            return false;
        Output = Value->Paused ? 1 : 0;
        return true;
    }

    bool VideoSystem::AnimationLooping(int& Output, int AnimationId, const char* Command, std::string* Error) const
    {
        const Animation* Value = RequireAnimation(AnimationId, Command, Error);
        if (!Value)
            return false;
        Output = Value->Looping ? 1 : 0;
        return true;
    }

    bool VideoSystem::AnimationPositionX(int& Output, int AnimationId, std::string* Error) const
    {
        const Animation* Value = RequireAnimation(AnimationId, "ANIMATION POSITION X", Error);
        if (!Value)
            return false;
        Output = Value->X;
        return true;
    }

    bool VideoSystem::AnimationPositionY(int& Output, int AnimationId, std::string* Error) const
    {
        const Animation* Value = RequireAnimation(AnimationId, "ANIMATION POSITION Y", Error);
        if (!Value)
            return false;
        Output = Value->Y;
        return true;
    }

    bool VideoSystem::AnimationWidth(int& Output, int AnimationId, std::string* Error) const
    {
        const Animation* Value = RequireAnimation(AnimationId, "ANIMATION WIDTH", Error);
        if (!Value)
            return false;
        Output = Value->Width;
        return true;
    }

    bool VideoSystem::AnimationHeight(int& Output, int AnimationId, std::string* Error) const
    {
        const Animation* Value = RequireAnimation(AnimationId, "ANIMATION HEIGHT", Error);
        if (!Value)
            return false;
        Output = Value->Height;
        return true;
    }

    bool VideoSystem::AnimationSpeed(int& Output, int AnimationId, std::string* Error) const
    {
        const Animation* Value = RequireAnimation(AnimationId, "ANIMATION SPEED", Error);
        if (!Value)
            return false;
        Output = Value->Speed;
        return true;
    }

    bool VideoSystem::AnimationVolume(int& Output, int AnimationId, std::string* Error) const
    {
        const Animation* Value = RequireAnimation(AnimationId, "ANIMATION VOLUME", Error);
        if (!Value)
            return false;
        Output = Value->Volume;
        return true;
    }

    void VideoSystem::PaintFrames()
    {
        for (auto& [AnimationId, Value] : Animations_)
        {
            if (!Value.Playing)
                continue;
            // Repainted while paused too: a 3D frame clears the screen bitmap.
            if (!Paint(AnimationId, Value))
            {
                Value.Decoder->Pause();
                Value.Playing = false;
                Value.Paused = false;
                continue;
            }
            if (!Value.Paused && Value.Decoder->Finished())
            {
                if (Value.Looping)
                    Value.Playing = Value.Decoder->Start();
                else
                    Value.Playing = false;
            }
        }
    }

    bool VideoSystem::Paint(int AnimationId, Animation& Value)
    {
        const VideoFrame Frame = Value.Decoder->CurrentFrame();
        if (!Frame.Pixels || Value.Width <= 0 || Value.Height <= 0)
            return true;

        ImageStore& Store = Kernel_.ImageStoreRef();
        std::string Error;
        const SDL_Rect Destination{Value.X, Value.Y, Value.Width, Value.Height};
        if (Value.ImageId != 0)
        {
            SDL_Surface* Source = SDL_CreateSurfaceFrom(Frame.Width, Frame.Height, SDL_PIXELFORMAT_BGRA32,
                                                        const_cast<std::uint8_t*>(Frame.Pixels), Frame.Pitch);
            const bool Painted = Source && Store.PaintImage(Value.ImageId, Source, Destination, &Error);
            if (!Source)
                Error = SDL_GetError();
            if (!Painted)
                DBC_LOG_WARN("Animation {} stopped: {}", AnimationId, Error);
            SDL_DestroySurface(Source);
            return Painted;
        }

        SDL_Surface* Target = nullptr;
        if (Value.BitmapId == 0)
        {
            const int Current = Store.CurrentBitmap();
            if (Kernel_.Sprites().MaterializePresentedBobTrails(&Error))
                Target = Store.EnsureScreenBitmap(&Error);
            // Allocating the screen bitmap selects it; the program's current bitmap must not change.
            if (Current != Store.CurrentBitmap())
                (void)Store.SetCurrentBitmap(Current);
        }
        else
        {
            Target = Store.GetBitmapSurface(Value.BitmapId);
            if (!Target)
                Error = "bitmap " + std::to_string(Value.BitmapId) + " no longer exists";
        }
        if (!Target)
        {
            DBC_LOG_WARN("Animation {} stopped: {}", AnimationId, Error);
            return false;
        }

        SDL_Surface* Source = SDL_CreateSurfaceFrom(Frame.Width, Frame.Height, SDL_PIXELFORMAT_BGRA32,
                                                    const_cast<std::uint8_t*>(Frame.Pixels), Frame.Pitch);
        const bool Painted = Source && SDL_SetSurfaceBlendMode(Source, SDL_BLENDMODE_NONE) &&
                             SDL_BlitSurfaceScaled(Source, nullptr, Target, &Destination, SDL_SCALEMODE_LINEAR);
        if (!Painted)
            DBC_LOG_WARN("Animation {} stopped: painting failed: {}", AnimationId, SDL_GetError());
        SDL_DestroySurface(Source);
        Store.InvalidateBitmapGpuTexture(Value.BitmapId);
        return Painted;
    }

} // namespace dbc
