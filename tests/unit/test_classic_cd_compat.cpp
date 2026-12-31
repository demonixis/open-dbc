#include <doctest/doctest.h>

#include "engine/systems/audio_system.hpp"
#include "engine/systems/core_system.hpp"
#include "engine/systems/engine_kernel.hpp"
#include "engine/systems/file_io_system.hpp"
#include "engine/systems/image_store.hpp"
#include "engine/systems/object_manager.hpp"
#include "engine/systems/platform_io.hpp"
#include "engine/systems/text_system.hpp"
#include "engine/systems/video_system.hpp"
#include "interpreter/engine_builtin_registry.hpp"
#include "interpreter/execution_service.hpp"
#include "language/language_catalogue.hpp"
#include "language/language_profile.hpp"
#include "unique_suffix.hpp"

#include <SDL3/SDL.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{
    struct ScopedTempDir
    {
        std::filesystem::path Path;

        explicit ScopedTempDir(const std::string& Prefix)
        {
            Path =
                std::filesystem::temp_directory_path() / (Prefix + "-" + std::to_string(dbc::testing::UniqueSuffix()));
            std::filesystem::create_directories(Path);
        }

        ~ScopedTempDir()
        {
            std::error_code Ec;
            std::filesystem::remove_all(Path, Ec);
        }
    };

    void AppendLe16(std::vector<uint8_t>& Out, uint16_t Value)
    {
        Out.push_back(static_cast<uint8_t>(Value & 0xFFu));
        Out.push_back(static_cast<uint8_t>((Value >> 8u) & 0xFFu));
    }

    void AppendLe32(std::vector<uint8_t>& Out, uint32_t Value)
    {
        Out.push_back(static_cast<uint8_t>(Value & 0xFFu));
        Out.push_back(static_cast<uint8_t>((Value >> 8u) & 0xFFu));
        Out.push_back(static_cast<uint8_t>((Value >> 16u) & 0xFFu));
        Out.push_back(static_cast<uint8_t>((Value >> 24u) & 0xFFu));
    }

    void WriteBinaryFile(const std::filesystem::path& Path, const std::vector<uint8_t>& Bytes)
    {
        std::filesystem::create_directories(Path.parent_path());
        std::ofstream Out(Path, std::ios::binary);
        REQUIRE(Out.is_open());
        Out.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
        REQUIRE(Out.good());
    }

    void WriteTextFile(const std::filesystem::path& Path, const std::string& Text)
    {
        std::filesystem::create_directories(Path.parent_path());
        std::ofstream Out(Path, std::ios::binary);
        REQUIRE(Out.is_open());
        Out.write(Text.data(), static_cast<std::streamsize>(Text.size()));
        REQUIRE(Out.good());
    }

    std::vector<uint8_t> Make8BitShortPaletteBmp()
    {
        // 4x2 top-down 8-bit BMP with biClrUsed = 2, but pixels referencing indices 0, 1, 254, 255.
        constexpr uint32_t FileHeaderSize = 14u;
        constexpr uint32_t DibSize = 40u;
        constexpr uint32_t PaletteEntries = 2u;
        constexpr uint32_t PixelOffset = FileHeaderSize + DibSize + PaletteEntries * 4u;
        constexpr uint32_t PixelBytes = 8u;
        constexpr uint32_t TotalSize = PixelOffset + PixelBytes;

        std::vector<uint8_t> Bytes;
        Bytes.reserve(TotalSize);
        Bytes.push_back('B');
        Bytes.push_back('M');
        AppendLe32(Bytes, TotalSize);
        AppendLe32(Bytes, 0u);
        AppendLe32(Bytes, PixelOffset);

        AppendLe32(Bytes, DibSize);
        AppendLe32(Bytes, 4u);
        AppendLe32(Bytes, static_cast<uint32_t>(-2));
        AppendLe16(Bytes, 1u);
        AppendLe16(Bytes, 8u);
        AppendLe32(Bytes, 0u);
        AppendLe32(Bytes, PixelBytes);
        AppendLe32(Bytes, 0u);
        AppendLe32(Bytes, 0u);
        AppendLe32(Bytes, PaletteEntries);
        AppendLe32(Bytes, PaletteEntries);

        // BGR0 entries: [0]=red, [1]=green
        Bytes.insert(Bytes.end(), {0u, 0u, 255u, 0u});
        Bytes.insert(Bytes.end(), {0u, 255u, 0u, 0u});

        // Row 0: indices 0, 1, 254, 255; Row 1: indices 255, 254, 1, 0
        Bytes.insert(Bytes.end(), {0u, 1u, 254u, 255u});
        Bytes.insert(Bytes.end(), {255u, 254u, 1u, 0u});
        return Bytes;
    }

    std::vector<uint8_t> Make4BitBmp()
    {
        // 4x4 top-down 4-bit BMP (row stride = 4 bytes) with entry 1 = magenta (255, 0, 255).
        constexpr uint32_t FileHeaderSize = 14u;
        constexpr uint32_t DibSize = 40u;
        constexpr uint32_t PaletteEntries = 16u;
        constexpr uint32_t PixelOffset = FileHeaderSize + DibSize + PaletteEntries * 4u;
        constexpr uint32_t PixelBytes = 16u;
        constexpr uint32_t TotalSize = PixelOffset + PixelBytes;

        std::vector<uint8_t> Bytes;
        Bytes.reserve(TotalSize);
        Bytes.push_back('B');
        Bytes.push_back('M');
        AppendLe32(Bytes, TotalSize);
        AppendLe32(Bytes, 0u);
        AppendLe32(Bytes, PixelOffset);

        AppendLe32(Bytes, DibSize);
        AppendLe32(Bytes, 4u);
        AppendLe32(Bytes, static_cast<uint32_t>(-4));
        AppendLe16(Bytes, 1u);
        AppendLe16(Bytes, 4u);
        AppendLe32(Bytes, 0u);
        AppendLe32(Bytes, PixelBytes);
        AppendLe32(Bytes, 0u);
        AppendLe32(Bytes, 0u);
        AppendLe32(Bytes, PaletteEntries);
        AppendLe32(Bytes, PaletteEntries);

        // Entry 0: black; Entry 1: magenta (B=255, G=0, R=255); rest black
        Bytes.insert(Bytes.end(), {0u, 0u, 0u, 0u});
        Bytes.insert(Bytes.end(), {255u, 0u, 255u, 0u});
        for (uint32_t I = 2u; I < PaletteEntries; ++I)
            Bytes.insert(Bytes.end(), {0u, 0u, 0u, 0u});

        // 4 rows, each 4 bytes padded: high nibble = x0, low nibble = x1, next byte = x2/x3
        for (int Row = 0; Row < 4; ++Row)
            Bytes.insert(Bytes.end(), {0x11u, 0x11u, 0x00u, 0x00u});
        return Bytes;
    }

    std::vector<uint8_t> MakeMinimalAvi(uint32_t Width, uint32_t Height)
    {
        // RIFF AVI with LIST hdrl -> avih (56 bytes) and an undecodable iv41 payload.
        std::vector<uint8_t> Avih(56u, 0u);
        auto Put32 = [](std::vector<uint8_t>& Buf, size_t Offset, uint32_t Value)
        {
            Buf[Offset] = static_cast<uint8_t>(Value & 0xFFu);
            Buf[Offset + 1] = static_cast<uint8_t>((Value >> 8u) & 0xFFu);
            Buf[Offset + 2] = static_cast<uint8_t>((Value >> 16u) & 0xFFu);
            Buf[Offset + 3] = static_cast<uint8_t>((Value >> 24u) & 0xFFu);
        };
        Put32(Avih, 0u, 33333u);
        Put32(Avih, 16u, 10u);
        Put32(Avih, 24u, 1u);
        Put32(Avih, 32u, Width);
        Put32(Avih, 36u, Height);

        std::vector<uint8_t> Bytes;
        Bytes.insert(Bytes.end(), {'R', 'I', 'F', 'F'});
        const uint32_t HdrlPayloadSize = 4u + 8u + static_cast<uint32_t>(Avih.size());
        const uint32_t RiffSize = 4u + 8u + HdrlPayloadSize;
        AppendLe32(Bytes, RiffSize);
        Bytes.insert(Bytes.end(), {'A', 'V', 'I', ' '});
        Bytes.insert(Bytes.end(), {'L', 'I', 'S', 'T'});
        AppendLe32(Bytes, HdrlPayloadSize);
        Bytes.insert(Bytes.end(), {'h', 'd', 'r', 'l'});
        Bytes.insert(Bytes.end(), {'a', 'v', 'i', 'h'});
        AppendLe32(Bytes, static_cast<uint32_t>(Avih.size()));
        Bytes.insert(Bytes.end(), Avih.begin(), Avih.end());
        return Bytes;
    }

    std::vector<uint8_t> MakeValidMidi(std::initializer_list<uint8_t> Track)
    {
        std::vector<uint8_t> Bytes = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96, 'M', 'T', 'r', 'k'};
        const uint32_t Size = static_cast<uint32_t>(Track.size());
        Bytes.push_back(static_cast<uint8_t>((Size >> 24u) & 0xFFu));
        Bytes.push_back(static_cast<uint8_t>((Size >> 16u) & 0xFFu));
        Bytes.push_back(static_cast<uint8_t>((Size >> 8u) & 0xFFu));
        Bytes.push_back(static_cast<uint8_t>(Size & 0xFFu));
        Bytes.insert(Bytes.end(), Track.begin(), Track.end());
        return Bytes;
    }

    std::vector<uint8_t> MakeShortPcmWav(uint32_t SampleCount)
    {
        constexpr uint32_t SampleRate = 22050u;
        constexpr uint16_t Channels = 1u;
        constexpr uint16_t BitsPerSample = 16u;
        const uint32_t DataBytes = SampleCount * Channels * (BitsPerSample / 8u);
        std::vector<uint8_t> Bytes;
        Bytes.insert(Bytes.end(), {'R', 'I', 'F', 'F'});
        AppendLe32(Bytes, 36u + DataBytes);
        Bytes.insert(Bytes.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
        AppendLe32(Bytes, 16u);
        AppendLe16(Bytes, 1u);
        AppendLe16(Bytes, Channels);
        AppendLe32(Bytes, SampleRate);
        AppendLe32(Bytes, SampleRate * Channels * (BitsPerSample / 8u));
        AppendLe16(Bytes, Channels * (BitsPerSample / 8u));
        AppendLe16(Bytes, BitsPerSample);
        Bytes.insert(Bytes.end(), {'d', 'a', 't', 'a'});
        AppendLe32(Bytes, DataBytes);
        Bytes.insert(Bytes.end(), DataBytes, 0u);
        return Bytes;
    }
} // namespace

TEST_CASE("8-bit palettized BMPs with biClrUsed below pixel indices load cleanly via fallback")
{
    ScopedTempDir Temp("opendbc-bmp-palette");
    const std::filesystem::path BmpPath = Temp.Path / "short_palette.bmp";
    WriteBinaryFile(BmpPath, Make8BitShortPaletteBmp());

    SDL_Surface* Surface = dbc::LoadSurface(BmpPath.string());
    REQUIRE(Surface != nullptr);
    CHECK(Surface->w == 4);
    CHECK(Surface->h == 2);

    SDL_Surface* Rgba = SDL_ConvertSurface(Surface, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(Surface);
    REQUIRE(Rgba != nullptr);
    REQUIRE(SDL_LockSurface(Rgba));
    const auto* Row0 = static_cast<const uint8_t*>(Rgba->pixels);
    // Pixel 0 = red, Pixel 1 = green, Pixels 2..3 (out-of-palette 254/255) = black
    CHECK(Row0[0] == 255);
    CHECK(Row0[1] == 0);
    CHECK(Row0[2] == 0);
    CHECK(Row0[4] == 0);
    CHECK(Row0[5] == 255);
    CHECK(Row0[6] == 0);
    CHECK(Row0[8] == 0);
    CHECK(Row0[9] == 0);
    CHECK(Row0[10] == 0);
    CHECK(Row0[12] == 0);
    CHECK(Row0[13] == 0);
    CHECK(Row0[14] == 0);
    SDL_UnlockSurface(Rgba);
    SDL_DestroySurface(Rgba);

    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("bmp-palette", 32, 32));
    std::string Error;
    CHECK(Kernel.ImageStoreRef().LoadImageFile(BmpPath.string(), 1, 0, 0, &Error));
    CHECK(Kernel.ImageStoreRef().ImageExist(1) == 1);
}

TEST_CASE("4-bit BMPs upload cleanly as internal 3D model textures without blit errors")
{
    ScopedTempDir Temp("opendbc-4bit-bmp");
    const std::filesystem::path BmpPath = Temp.Path / "fourbit.bmp";
    WriteBinaryFile(BmpPath, Make4BitBmp());

    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("fourbit-bmp", 32, 32));
    const int ImageId = Kernel.ImageStoreRef().LoadImageInternalFromPath(BmpPath.string(), 0);
    REQUIRE(ImageId != 0);
    const dbc::Image* Loaded = Kernel.ImageStoreRef().GetImage(ImageId);
    REQUIRE(Loaded != nullptr);
    REQUIRE(Loaded->Surface != nullptr);
    CHECK(Loaded->Surface->format == SDL_PIXELFORMAT_RGBA32);
    CHECK(Loaded->GpuTexture != nullptr);
    CHECK(Loaded->Width == 4);
    CHECK(Loaded->Height == 4);

    REQUIRE(SDL_LockSurface(Loaded->Surface));
    const auto* Pixels = static_cast<const uint8_t*>(Loaded->Surface->pixels);
    CHECK(Pixels[0] == 255);
    CHECK(Pixels[1] == 0);
    CHECK(Pixels[2] == 255);
    CHECK(Pixels[3] == 255);
    SDL_UnlockSurface(Loaded->Surface);

    const int DividedId = Kernel.ImageStoreRef().LoadImageInternalFromPath(BmpPath.string(), 2);
    CHECK(DividedId != 0);
}

TEST_CASE("DirectX text .X repair normalizes MeshMaterialList semicolon-comma lists and preserves retry errors")
{
    ScopedTempDir Temp("opendbc-x-repair");
    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("x-repair", 32, 32));

    const std::string BothQuirks =
        "xof 0302txt 0064\n"
        "Frame Root {\n"
        "  FrameTransformMatrix {\n"
        "    1.0,0.0,0.0,0.0,\n"
        "    0.0,1.0,0.0,0.0,\n"
        "    0.0,0.0,1.0,0.0,\n"
        "    0.0,0.0,0.0,1.0;\n"
        "  }\n"
        "  Mesh Box {\n"
        "    4;\n"
        "    0.0;0.0;0.0;,\n"
        "    1.0;0.0;0.0;,\n"
        "    1.0;1.0;0.0;,\n"
        "    0.0;1.0;0.0;;\n"
        "    2;\n"
        "    3;0,1,2;,\n"
        "    3;0,2,3;;\n"
        "    MeshMaterialList {\n"
        "      2;\n"
        "      2;\n"
        "      0;,\n"
        "      1;;\n"
        "      Material {\n"
        "        1.0,1.0,1.0,1.0;;\n"
        "        10.0;\n"
        "        0.0,0.0,0.0;;\n"
        "        0.0,0.0,0.0;;\n"
        "      }\n"
        "      Material {\n"
        "        0.5,0.5,0.5,1.0;;\n"
        "        10.0;\n"
        "        0.0,0.0,0.0;;\n"
        "        0.0,0.0,0.0;;\n"
        "      }\n"
        "    }\n"
        "  }\n"
        "}\n";
    const std::filesystem::path BothPath = Temp.Path / "house.x";
    WriteTextFile(BothPath, BothQuirks);
    std::string Error;
    REQUIRE_MESSAGE(Kernel.Objects().LoadObject(BothPath.string(), 1, 0, 0, &Error), Error);
    CHECK(Kernel.Objects().ObjectExist(1) == 1);

    // Retry failure must preserve the post-repair error instead of pass-1's stale FrameTransformMatrix error.
    const std::string UnrepairableAfterMatrix =
        "xof 0302txt 0064\n"
        "Frame Root {\n"
        "  FrameTransformMatrix {\n"
        "    1.0,0.0,0.0,0.0,\n"
        "    0.0,1.0,0.0,0.0,\n"
        "    0.0,0.0,1.0,0.0,\n"
        "    0.0,0.0,0.0,1.0;\n"
        "  }\n"
        "  Mesh Broken {\n"
        "    not_a_number;\n"
        "  }\n"
        "}\n";
    const std::filesystem::path BrokenPath = Temp.Path / "broken.x";
    WriteTextFile(BrokenPath, UnrepairableAfterMatrix);
    Error.clear();
    CHECK_FALSE(Kernel.Objects().LoadObject(BrokenPath.string(), 2, 0, 0, &Error));
    CHECK(Error.find("Semicolon expected") == std::string::npos);
    CHECK(Error.find("Number expected") != std::string::npos);
}

TEST_CASE("Inert AVI animations report RIFF avih dimensions and 0x0 inert PLACE ANIMATION does not abort")
{
    ScopedTempDir Temp("opendbc-inert-avi");
    const std::filesystem::path AviPath = Temp.Path / "demo1.avi";
    WriteBinaryFile(AviPath, MakeMinimalAvi(80u, 60u));
    const std::filesystem::path UnknownPath = Temp.Path / "unknown.bin";
    WriteTextFile(UnknownPath, "not a video container");

    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("inert-avi", 32, 32));
    std::string Error;
    REQUIRE_MESSAGE(Kernel.Video().LoadAnimation(AviPath.string(), 1, &Error), Error);

    int Width = 0;
    int Height = 0;
    REQUIRE(Kernel.Video().AnimationWidth(Width, 1, &Error));
    REQUIRE(Kernel.Video().AnimationHeight(Height, 1, &Error));
    CHECK(Width == 80);
    CHECK(Height == 60);
    CHECK(Kernel.Video().PlaceAnimation(1, dbc::AnimationArea{0, 0, Width, Height}, &Error));

    REQUIRE_MESSAGE(Kernel.Video().LoadAnimation(UnknownPath.string(), 2, &Error), Error);
    REQUIRE(Kernel.Video().AnimationWidth(Width, 2, &Error));
    REQUIRE(Kernel.Video().AnimationHeight(Height, 2, &Error));
    CHECK(Width == 0);
    CHECK(Height == 0);
    CHECK(Kernel.Video().PlaceAnimation(2, dbc::AnimationArea{12, 34, 12, 34}, &Error));
    int PosX = 0;
    int PosY = 0;
    REQUIRE(Kernel.Video().AnimationPositionX(PosX, 2, &Error));
    REQUIRE(Kernel.Video().AnimationPositionY(PosY, 2, &Error));
    CHECK(PosX == 12);
    CHECK(PosY == 34);

    // Non-matching invalid area (zero width with positive height) still fails validation.
    Error.clear();
    CHECK_FALSE(Kernel.Video().PlaceAnimation(2, dbc::AnimationArea{10, 20, 10, 40}, &Error));
    CHECK(Error == "PLACE ANIMATION requires an area with a positive width and height");
}

TEST_CASE("LOAD MUSIC prefers built-in MIDI synthesis over a sibling WAV file")
{
    ScopedTempDir Temp("opendbc-midi-priority");
    const std::filesystem::path MidiPath = Temp.Path / "sample.mid";
    const std::filesystem::path WavPath = Temp.Path / "sample.wav";
    // Valid ~0.75s MIDI note sitting next to a tiny 5ms WAV (like CD1 help/tutorial/programs/sample07.dba).
    WriteBinaryFile(MidiPath, MakeValidMidi({0x00, 0x90, 60, 100, 0xA5, 0x40, 0x80, 60, 0, 0x00, 0xFF, 0x2F, 0x00}));
    WriteBinaryFile(WavPath, MakeShortPcmWav(110u));

    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("midi-priority", 16, 16));
    std::string Error;
    REQUIRE_MESSAGE(Kernel.Audio().LoadMusic(MidiPath.string(), 1, &Error), Error);
    REQUIRE_MESSAGE(Kernel.Audio().PlayMusic(1, &Error), Error);
    SDL_Delay(150);
    int Playing = 0;
    REQUIRE(Kernel.Audio().MusicPlaying(Playing, 1, &Error));
    CHECK(Playing == 1);
    REQUIRE(Kernel.Audio().DeleteMusic(1, &Error));

    // A corrupt MIDI still falls back to a valid sibling WAV cleanly.
    const std::filesystem::path BadMidi = Temp.Path / "broken.mid";
    const std::filesystem::path SiblingWav = Temp.Path / "broken.wav";
    WriteTextFile(BadMidi, "corrupt midi bytes");
    WriteBinaryFile(SiblingWav, MakeShortPcmWav(4410u));
    CHECK(Kernel.Audio().LoadMusic(BadMidi.string(), 2, &Error));
}

TEST_CASE("Case-insensitive path lookup works for #INCLUDE, OPEN TO READ, and FILE EXIST")
{
    ScopedTempDir Temp("opendbc-ci-paths");
    WriteTextFile(Temp.Path / "subdir/helper.dba", "function AddTwo(v)\nendfunction v + 2\n");
    WriteTextFile(Temp.Path / "subdir/payload.txt", "hello-classic\n");
    const std::filesystem::path MainPath = Temp.Path / "main.dba";
    WriteTextFile(MainPath, "#include \"SUBDIR/HELPER.DBA\"\nx = AddTwo(40)\nend\n");

    std::string LoadError;
    const auto RootUnit =
        dbc::interpreter::LoadSourceUnitFromDisk(MainPath, dbc::language::LanguageProfile::Dbc, LoadError);
    REQUIRE_MESSAGE(RootUnit.has_value(), LoadError);

    dbc::interpreter::ExecutionRequest Request;
    Request.RootLogicalPath = MainPath;
    Request.Profile = dbc::language::LanguageProfile::Dbc;
    Request.Sources.push_back(*RootUnit);
    Request.LoadMissingSource = dbc::interpreter::LoadSourceUnitFromDisk;
    const dbc::interpreter::SourceAnalysis Analysis = dbc::interpreter::AnalyzeSources(std::move(Request));
    CHECK(Analysis.Success());
    CHECK(Analysis.Inspection.SourceCount == 2u);

    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("ci-paths", 16, 16));
    std::string IoError;
    REQUIRE_MESSAGE(Kernel.FileIO().OpenToRead(1, (Temp.Path / "SUBDIR/PAYLOAD.TXT").string(), &IoError), IoError);
    std::string Line;
    REQUIRE_MESSAGE(Kernel.FileIO().FileReadString(Line, 1, &IoError), IoError);
    CHECK(Line == "hello-classic");
    REQUIRE(Kernel.FileIO().CloseFile(1, &IoError));

    dbc::interpreter::detail::BuiltinContext Context;
    Context.Kernel = &Kernel;
    Context.Profile = dbc::language::LanguageProfile::Dbc;
    Context.AssetRoot = Temp.Path;
    dbc::interpreter::detail::BuiltinValue Found;
    std::string BuiltinError;
    REQUIRE_MESSAGE(dbc::interpreter::detail::InvokeFunction(
                        Context, dbc::language::SymbolId::Function_FileExist,
                        {dbc::interpreter::detail::BuiltinValue::FromString("SUBDIR/PAYLOAD.TXT")}, Found,
                        BuiltinError),
                    BuiltinError);
    CHECK(Found.AsNumber() == 1.0);

    dbc::interpreter::detail::BuiltinValue Missing;
    REQUIRE_MESSAGE(dbc::interpreter::detail::InvokeFunction(
                        Context, dbc::language::SymbolId::Function_FileExist,
                        {dbc::interpreter::detail::BuiltinValue::FromString("SUBDIR/NOPE.TXT")}, Missing,
                        BuiltinError),
                    BuiltinError);
    CHECK(Missing.AsNumber() == 0.0);
}

TEST_CASE("TextSystem transcodes Windows-1252 accented text while preserving valid UTF-8")
{
    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("cp1252-text", 320, 64));
    std::string Error;
    REQUIRE_MESSAGE(Kernel.ImageStoreRef().CreateBitmap(1, 320, 64, &Error), Error);
    REQUIRE_MESSAGE(Kernel.ImageStoreRef().SetCurrentBitmap(1, &Error), Error);

    // "Effacer l'écran N°1 € Œ" in Windows-1252 vs UTF-8
    const std::string Cp1252 = "Effacer l'\xE9" "cran N\xB0" "1 \x80 \x8C";
    const std::string Utf8 = "Effacer l'\xC3\xA9" "cran N\xC2\xB0" "1 \xE2\x82\xAC \xC5\x92";

    const int Cp1252Width = Kernel.Text().TextWidthPx(Cp1252);
    const int Utf8Width = Kernel.Text().TextWidthPx(Utf8);
    CHECK(Cp1252Width > 0);
    CHECK(Cp1252Width == Utf8Width);

    Kernel.Text().InkForeColor() = 0xFFFFFF;
    REQUIRE_MESSAGE(Kernel.Text().DrawText(4, 4, Cp1252, &Error), Error);

    SDL_Surface* Bitmap = Kernel.ImageStoreRef().GetBitmapSurface(1);
    REQUIRE(Bitmap != nullptr);
    SDL_Surface* Rgba = SDL_ConvertSurface(Bitmap, SDL_PIXELFORMAT_RGBA32);
    REQUIRE(Rgba != nullptr);
    REQUIRE(SDL_LockSurface(Rgba));
    int NonZeroPixels = 0;
    const auto* Pixels = static_cast<const uint8_t*>(Rgba->pixels);
    for (int Y = 0; Y < Rgba->h; ++Y)
    {
        const uint8_t* Row = Pixels + static_cast<size_t>(Y) * Rgba->pitch;
        for (int X = 0; X < Rgba->w; ++X)
        {
            if (Row[X * 4] > 0 || Row[X * 4 + 1] > 0 || Row[X * 4 + 2] > 0)
                ++NonZeroPixels;
        }
    }
    SDL_UnlockSurface(Rgba);
    SDL_DestroySurface(Rgba);
    CHECK(NonZeroPixels > 50);

    // Valid UTF-8 input is not double-encoded.
    const std::string ValidUtf8 = "Caf\xC3\xA9 \xE2\x82\xAC";
    const std::string ValidUtf8Ascii = "Cafe E";
    CHECK(Kernel.Text().TextWidthPx(ValidUtf8) > 0);
    CHECK(Kernel.Text().TextWidthPx(ValidUtf8) < Kernel.Text().TextWidthPx(ValidUtf8Ascii) * 2);
}
