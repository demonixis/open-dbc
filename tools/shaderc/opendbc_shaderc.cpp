// Compiles one engine shader source to the canonical files the engine loads:
// <stem>.vert.spv, <stem>.frag.spv, <stem>.vert.msl and <stem>.frag.msl from VSMain and
// PSMain, plus any extra vertex/fragment/compute entry points named with their stems.
// Non-multiview shaders use SDL_shadercross directly so outputs stay byte-identical to
// runtime effects; --multiview uses in-process DXC (SM 6.2 / Vulkan 1.2) and SPIRV-Cross
// (MSL 3.0 with Metal Vertex Amplification [[amplification_id]] / [[render_target_array_index]]).

#include "path_utf8.hpp"
#include <SDL3/SDL.h>
#include <SDL3_shadercross/SDL_shadercross.h>
#include <spirv_cross_c.h>

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#define DBC_DXC_CALL __stdcall
#else
#define DBC_DXC_CALL
#endif

namespace
{
    using DxcHResult = std::int32_t;
    using DxcBool = std::int32_t;
    using DxcULong = unsigned long;

    struct DxcGuid
    {
        Uint32 Data1;
        Uint16 Data2;
        Uint16 Data3;
        Uint8 Data4[8];
    };

    enum DxcOutKind : std::uint32_t
    {
        DxcOutNone = 0,
        DxcOutObject = 1,
        DxcOutErrors = 2,
    };

    constexpr Uint32 DxcCpUtf8 = 65001u;

    struct DxcBuffer
    {
        const void* Ptr;
        std::size_t Size;
        Uint32 Encoding;
    };

    struct DxcBlob;
    struct DxcBlobVtbl
    {
        DxcHResult(DBC_DXC_CALL* QueryInterface)(DxcBlob* This, const void* Riid, void** PpvObject);
        DxcULong(DBC_DXC_CALL* AddRef)(DxcBlob* This);
        DxcULong(DBC_DXC_CALL* Release)(DxcBlob* This);
        void*(DBC_DXC_CALL* GetBufferPointer)(DxcBlob* This);
        std::size_t(DBC_DXC_CALL* GetBufferSize)(DxcBlob* This);
    };
    struct DxcBlob
    {
        const DxcBlobVtbl* LpVtbl;
    };

    struct DxcBlobUtf8;
    struct DxcBlobUtf8Vtbl
    {
        DxcHResult(DBC_DXC_CALL* QueryInterface)(DxcBlobUtf8* This, const void* Riid, void** PpvObject);
        DxcULong(DBC_DXC_CALL* AddRef)(DxcBlobUtf8* This);
        DxcULong(DBC_DXC_CALL* Release)(DxcBlobUtf8* This);
        void*(DBC_DXC_CALL* GetBufferPointer)(DxcBlobUtf8* This);
        std::size_t(DBC_DXC_CALL* GetBufferSize)(DxcBlobUtf8* This);
        DxcHResult(DBC_DXC_CALL* GetEncoding)(DxcBlobUtf8* This, DxcBool* Known, Uint32* CodePage);
        const char*(DBC_DXC_CALL* GetStringPointer)(DxcBlobUtf8* This);
        std::size_t(DBC_DXC_CALL* GetStringLength)(DxcBlobUtf8* This);
    };
    struct DxcBlobUtf8
    {
        const DxcBlobUtf8Vtbl* LpVtbl;
    };

    struct DxcResult;
    struct DxcResultVtbl
    {
        DxcHResult(DBC_DXC_CALL* QueryInterface)(DxcResult* This, const void* Riid, void** PpvObject);
        DxcULong(DBC_DXC_CALL* AddRef)(DxcResult* This);
        DxcULong(DBC_DXC_CALL* Release)(DxcResult* This);
        DxcHResult(DBC_DXC_CALL* GetStatus)(DxcResult* This, DxcHResult* Status);
        DxcHResult(DBC_DXC_CALL* GetResult)(DxcResult* This, DxcBlob** Result);
        DxcHResult(DBC_DXC_CALL* GetErrorBuffer)(DxcResult* This, void** Errors);
        DxcBool(DBC_DXC_CALL* HasOutput)(DxcResult* This, DxcOutKind OutKind);
        DxcHResult(DBC_DXC_CALL* GetOutput)(DxcResult* This, DxcOutKind OutKind, const void* Iid, void** PpvObject,
                                            void** OutputName);
        Uint32(DBC_DXC_CALL* GetNumOutputs)(DxcResult* This);
        DxcOutKind(DBC_DXC_CALL* GetOutputByIndex)(DxcResult* This, Uint32 Index);
        DxcOutKind(DBC_DXC_CALL* PrimaryOutput)(DxcResult* This);
    };
    struct DxcResult
    {
        const DxcResultVtbl* LpVtbl;
    };

    struct DxcCompiler3;
    struct DxcCompiler3Vtbl
    {
        DxcHResult(DBC_DXC_CALL* QueryInterface)(DxcCompiler3* This, const void* Riid, void** PpvObject);
        DxcULong(DBC_DXC_CALL* AddRef)(DxcCompiler3* This);
        DxcULong(DBC_DXC_CALL* Release)(DxcCompiler3* This);
        DxcHResult(DBC_DXC_CALL* Compile)(DxcCompiler3* This, const DxcBuffer* Source, const wchar_t* const* Arguments,
                                          Uint32 ArgCount, void* IncludeHandler, const void* Riid, void** Result);
        DxcHResult(DBC_DXC_CALL* Disassemble)(DxcCompiler3* This, const DxcBuffer* Object, const void* Riid,
                                              void** Result);
    };
    struct DxcCompiler3
    {
        const DxcCompiler3Vtbl* LpVtbl;
    };

    struct DxcUtils;
    struct DxcUtilsVtbl
    {
        DxcHResult(DBC_DXC_CALL* QueryInterface)(void* Self, const void* Riid, void** PpvObject);
        DxcULong(DBC_DXC_CALL* AddRef)(void* Self);
        DxcULong(DBC_DXC_CALL* Release)(void* Self);
        DxcHResult(DBC_DXC_CALL* CreateBlobFromBlob)(void* Self, DxcBlob* Blob, Uint32 Offset, Uint32 Length,
                                                     DxcBlob** Result);
        DxcHResult(DBC_DXC_CALL* CreateBlobFromPinned)(void* Self, const void* Data, Uint32 Size, Uint32 CodePage,
                                                       void** BlobEncoding);
        DxcHResult(DBC_DXC_CALL* MoveToBlob)(void* Self, const void* Data, void* Malloc, Uint32 Size, Uint32 CodePage,
                                             void** BlobEncoding);
        DxcHResult(DBC_DXC_CALL* CreateBlob)(void* Self, const void* Data, Uint32 Size, Uint32 CodePage,
                                             void** BlobEncoding);
        DxcHResult(DBC_DXC_CALL* LoadFile)(void* Self, const wchar_t* FileName, Uint32* CodePage, void** BlobEncoding);
        DxcHResult(DBC_DXC_CALL* CreateReadOnlyStreamFromBlob)(void* Self, DxcBlob* Blob, void** Stream);
        DxcHResult(DBC_DXC_CALL* CreateDefaultIncludeHandler)(void* Self, void** Result);
    };
    struct DxcUtils
    {
        const DxcUtilsVtbl* LpVtbl;
    };

    struct DxcUnknown;
    struct DxcUnknownVtbl
    {
        DxcHResult(DBC_DXC_CALL* QueryInterface)(void* Self, const void* Riid, void** PpvObject);
        DxcULong(DBC_DXC_CALL* AddRef)(void* Self);
        DxcULong(DBC_DXC_CALL* Release)(void* Self);
    };
    struct DxcUnknown
    {
        const DxcUnknownVtbl* LpVtbl;
    };

    constexpr DxcGuid KClsidDxcCompiler{0x73e22d93u, 0xe6ceu, 0x47f3u,
                                        {0xb5u, 0xbfu, 0xf0u, 0x66u, 0x4fu, 0x39u, 0xc1u, 0xb0u}};
    constexpr DxcGuid KClsidDxcUtils{0x6245d6afu, 0x66e0u, 0x48fdu,
                                     {0x80u, 0xb4u, 0x4du, 0x27u, 0x17u, 0x96u, 0x74u, 0x8cu}};
    constexpr Uint8 KIidDxcCompiler3[16]{0x87u, 0x46u, 0x8Bu, 0x22u, 0x6Au, 0x5Au, 0x30u, 0x47u,
                                         0x90u, 0x0Cu, 0x97u, 0x02u, 0xB2u, 0x20u, 0x3Fu, 0x54u};
    constexpr Uint8 KIidDxcUtils[16]{0xcbu, 0xc4u, 0x05u, 0x46u, 0x19u, 0x20u, 0x2au, 0x49u,
                                     0xadu, 0xa4u, 0x65u, 0xf2u, 0x0bu, 0xb7u, 0xd6u, 0x7fu};
    constexpr Uint8 KIidDxcResult[16]{0xDAu, 0x6Cu, 0x34u, 0x58u, 0xE7u, 0xDDu, 0x97u, 0x44u,
                                      0x94u, 0x61u, 0x6Fu, 0x87u, 0xAFu, 0x5Eu, 0x06u, 0x59u};
    constexpr Uint8 KIidDxcBlob[16]{0x08u, 0xFBu, 0xA5u, 0x8Bu, 0x95u, 0x51u, 0xE2u, 0x40u,
                                    0xACu, 0x58u, 0x0Du, 0x98u, 0x9Cu, 0x3Au, 0x01u, 0x02u};
    constexpr Uint8 KIidDxcBlobUtf8[16]{0xC9u, 0x36u, 0xA6u, 0x3Du, 0x71u, 0xBAu, 0x24u, 0x40u,
                                        0xA3u, 0x01u, 0x30u, 0xCBu, 0xF1u, 0x25u, 0x30u, 0x5Bu};
} // namespace

extern "C"
{
    DxcHResult DBC_DXC_CALL DxcCreateInstance(const void* Rclsid, const void* Riid, void** Ppv);
}

namespace
{
    struct SdlBuffer
    {
        void* Value = nullptr;

        ~SdlBuffer()
        {
            SDL_free(Value);
        }

        SdlBuffer() = default;
        SdlBuffer(const SdlBuffer&) = delete;
        SdlBuffer& operator=(const SdlBuffer&) = delete;
    };

    template <typename ComType>
    struct ComPtr
    {
        ComType* Value = nullptr;

        ~ComPtr()
        {
            if (Value)
            {
                Value->LpVtbl->Release(Value);
            }
        }

        ComPtr() = default;
        ComPtr(const ComPtr&) = delete;
        ComPtr& operator=(const ComPtr&) = delete;
    };

    struct SpvcContextDeleter
    {
        void operator()(spvc_context Context) const
        {
            if (Context != nullptr)
            {
                spvc_context_destroy(Context);
            }
        }
    };
    using SpvcContext = std::unique_ptr<spvc_context_s, SpvcContextDeleter>;

    struct StageJob
    {
        std::string EntryPoint;
        std::string OutputStem;
        SDL_ShaderCross_ShaderStage Stage = SDL_SHADERCROSS_SHADERSTAGE_VERTEX;
    };

    const char* StageSuffix(SDL_ShaderCross_ShaderStage Stage)
    {
        switch (Stage)
        {
            case SDL_SHADERCROSS_SHADERSTAGE_VERTEX:
                return "vert";
            case SDL_SHADERCROSS_SHADERSTAGE_FRAGMENT:
                return "frag";
            case SDL_SHADERCROSS_SHADERSTAGE_COMPUTE:
                return "comp";
        }
        return "unknown";
    }

    bool ReadText(const std::filesystem::path& Path, std::string& Text)
    {
        std::ifstream Stream(Path, std::ios::binary);
        if (!Stream)
        {
            return false;
        }
        Text.assign(std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>());
        return !Stream.bad();
    }

    bool WriteBytes(const std::filesystem::path& Path, const void* Bytes, std::size_t Size)
    {
        std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
        Stream.write(static_cast<const char*>(Bytes), static_cast<std::streamsize>(Size));
        Stream.close();
        if (!Stream)
        {
            std::fprintf(stderr, "opendbc_shaderc: cannot write %s\n", dbc::PathToUtf8(Path).c_str());
            return false;
        }
        return true;
    }

    const char* SpirvCapabilityName(Uint32 Capability)
    {
        switch (Capability)
        {
            case 1u:
                return "Shader";
            case 9u:
                return "Float16";
            case 10u:
                return "Float64";
            case 11u:
                return "Int64";
            case 22u:
                return "Int16";
            case 32u:
                return "ClipDistance";
            case 33u:
                return "CullDistance";
            case 34u:
                return "ImageCubeArray";
            case 35u:
                return "SampleRateShading";
            case 39u:
                return "Int8";
            case 40u:
                return "InputAttachment";
            case 43u:
                return "Sampled1D";
            case 44u:
                return "Image1D";
            case 46u:
                return "SampledBuffer";
            case 47u:
                return "ImageBuffer";
            case 49u:
                return "StorageImageExtendedFormats";
            case 50u:
                return "ImageQuery";
            case 51u:
                return "DerivativeControl";
            case 4433u:
                return "StorageBuffer16BitAccess";
            case 4434u:
                return "UniformAndStorageBuffer16BitAccess";
            case 4435u:
                return "StoragePushConstant16";
            case 4436u:
                return "StorageInputOutput16";
            case 4439u:
                return "MultiView";
            case 4472u:
                return "RayQueryKHR";
            case 5301u:
                return "ShaderNonUniform";
            case 5302u:
                return "RuntimeDescriptorArray";
            case 5307u:
                return "SampledImageArrayNonUniformIndexing";
            case 5308u:
                return "StorageBufferArrayNonUniformIndexing";
            default:
                return "Unknown";
        }
    }

    // Strict non-bindless allowlist of SPIR-V capabilities supported by SDL3 Vulkan.
    // Explicitly rejects bindless (5301-5308), RayQueryKHR (4472), StorageInputOutput16 (4436),
    // *16BitAccess (4433-4435), Int16 (22), Int8 (39), Float64 (10), Int64 (11), and ClipDistance (32).
    bool IsAllowedSpirvCapability(Uint32 Capability, bool Multiview)
    {
        switch (Capability)
        {
            case 1u:  // Shader
            case 9u:  // Float16
            case 34u: // ImageCubeArray
            case 35u: // SampleRateShading
            case 40u: // InputAttachment
            case 43u: // Sampled1D
            case 44u: // Image1D
            case 46u: // SampledBuffer
            case 47u: // ImageBuffer
            case 49u: // StorageImageExtendedFormats
            case 50u: // ImageQuery
            case 51u: // DerivativeControl
                return true;
            case 4439u: // MultiView
                return Multiview;
            default:
                return false;
        }
    }

    bool ValidateSpirv(const Uint8* Spirv, std::size_t SpirvSize, bool Multiview, bool& UsesViewIndex,
                       std::string& Error)
    {
        UsesViewIndex = false;
        if (SpirvSize < 20u || (SpirvSize % 4u) != 0u)
        {
            Error = "invalid SPIR-V binary size";
            return false;
        }
        const auto ReadWord = [Spirv](std::size_t WordIndex) -> Uint32
        {
            const std::size_t Offset = WordIndex * 4u;
            return static_cast<Uint32>(Spirv[Offset]) | (static_cast<Uint32>(Spirv[Offset + 1u]) << 8u) |
                   (static_cast<Uint32>(Spirv[Offset + 2u]) << 16u) | (static_cast<Uint32>(Spirv[Offset + 3u]) << 24u);
        };
        if (ReadWord(0u) != 0x07230203u)
        {
            Error = "invalid SPIR-V magic";
            return false;
        }
        const std::size_t WordCount = SpirvSize / 4u;
        for (std::size_t Index = 5u; Index < WordCount;)
        {
            const Uint32 Word = ReadWord(Index);
            const Uint32 Opcode = Word & 0xFFFFu;
            const Uint32 Count = Word >> 16u;
            if (Count == 0u || Index + Count > WordCount)
            {
                Error = "malformed SPIR-V instruction";
                return false;
            }
            if (Opcode == 17u) // OpCapability
            {
                if (Count < 2u)
                {
                    Error = "malformed OpCapability instruction";
                    return false;
                }
                const Uint32 Capability = ReadWord(Index + 1u);
                if (!IsAllowedSpirvCapability(Capability, Multiview))
                {
                    Error = "unsupported SPIR-V capability " + std::string(SpirvCapabilityName(Capability)) + " (" +
                            std::to_string(Capability) + ")";
                    return false;
                }
                if (Capability == 4439u)
                {
                    UsesViewIndex = true;
                }
            }
            else if (Opcode == 71u && Count >= 4u) // OpDecorate
            {
                const Uint32 Decoration = ReadWord(Index + 2u);
                const Uint32 BuiltIn = ReadWord(Index + 3u);
                if (Decoration == 11u && BuiltIn == 4440u) // BuiltIn ViewIndex
                {
                    UsesViewIndex = true;
                }
            }
            Index += Count;
        }
        return true;
    }

    bool CompileSpirvInProcessDxc(const std::string& Source, const std::string& IncludeDirectory,
                                  const std::string& SourceName, const char* EntryPoint,
                                  SDL_ShaderCross_ShaderStage Stage, std::vector<Uint8>& OutSpirv)
    {
        ComPtr<DxcCompiler3> Compiler;
        ComPtr<DxcUtils> Utils;
        ComPtr<DxcUnknown> IncludeHandler;

        if (DxcCreateInstance(&KClsidDxcCompiler, KIidDxcCompiler3, reinterpret_cast<void**>(&Compiler.Value)) < 0 ||
            !Compiler.Value)
        {
            std::fprintf(stderr, "opendbc_shaderc: %s: DxcCreateInstance(IDxcCompiler3) failed\n", EntryPoint);
            return false;
        }
        if (DxcCreateInstance(&KClsidDxcUtils, KIidDxcUtils, reinterpret_cast<void**>(&Utils.Value)) < 0 ||
            !Utils.Value)
        {
            std::fprintf(stderr, "opendbc_shaderc: %s: DxcCreateInstance(IDxcUtils) failed\n", EntryPoint);
            return false;
        }
        if (Utils.Value->LpVtbl->CreateDefaultIncludeHandler(Utils.Value,
                                                             reinterpret_cast<void**>(&IncludeHandler.Value)) < 0 ||
            !IncludeHandler.Value)
        {
            std::fprintf(stderr, "opendbc_shaderc: %s: CreateDefaultIncludeHandler failed\n", EntryPoint);
            return false;
        }

        SdlBuffer EntryWide;
        EntryWide.Value = SDL_iconv_string("WCHAR_T", "UTF-8", EntryPoint, SDL_strlen(EntryPoint) + 1);
        if (!EntryWide.Value)
        {
            std::fprintf(stderr, "opendbc_shaderc: %s: entrypoint UTF-8 conversion failed\n", EntryPoint);
            return false;
        }

        SdlBuffer IncludeWide;
        if (!IncludeDirectory.empty())
        {
            IncludeWide.Value =
                SDL_iconv_string("WCHAR_T", "UTF-8", IncludeDirectory.c_str(), IncludeDirectory.size() + 1);
            if (!IncludeWide.Value)
            {
                std::fprintf(stderr, "opendbc_shaderc: %s: include directory UTF-8 conversion failed\n", EntryPoint);
                return false;
            }
        }

        SdlBuffer NameWide;
        if (!SourceName.empty())
        {
            NameWide.Value = SDL_iconv_string("WCHAR_T", "UTF-8", SourceName.c_str(), SourceName.size() + 1);
        }

        const wchar_t* Profile = Stage == SDL_SHADERCROSS_SHADERSTAGE_VERTEX     ? L"vs_6_2"
                                 : Stage == SDL_SHADERCROSS_SHADERSTAGE_FRAGMENT ? L"ps_6_2"
                                                                                 : L"cs_6_2";
        std::vector<const wchar_t*> Args;
        Args.push_back(L"-E");
        Args.push_back(static_cast<const wchar_t*>(EntryWide.Value));
        if (IncludeWide.Value)
        {
            Args.push_back(L"-I");
            Args.push_back(static_cast<const wchar_t*>(IncludeWide.Value));
        }
        Args.push_back(L"-T");
        Args.push_back(Profile);
        Args.push_back(L"-enable-16bit-types");
        Args.push_back(L"-Wno-conversion");
        Args.push_back(L"-spirv");
        Args.push_back(L"-fspv-target-env=vulkan1.2");
        Args.push_back(L"-fspv-flatten-resource-arrays");
        Args.push_back(L"-fspv-preserve-bindings");
        Args.push_back(L"-fspv-preserve-interface");
        if (NameWide.Value)
        {
            Args.push_back(static_cast<const wchar_t*>(NameWide.Value));
        }

        const DxcBuffer SourceBuffer{Source.data(), Source.size(), DxcCpUtf8};
        ComPtr<DxcResult> Result;
        const DxcHResult CompileHr = Compiler.Value->LpVtbl->Compile(
            Compiler.Value, &SourceBuffer, Args.data(), static_cast<Uint32>(Args.size()), IncludeHandler.Value,
            KIidDxcResult, reinterpret_cast<void**>(&Result.Value));
        if (CompileHr < 0 || !Result.Value)
        {
            std::fprintf(stderr, "opendbc_shaderc: %s: DXC Compile failed (0x%X)\n", EntryPoint,
                         static_cast<unsigned int>(CompileHr));
            return false;
        }

        DxcHResult Status = 0;
        ComPtr<DxcBlob> ObjectBlob;
        const DxcHResult GetObjectHr = Result.Value->LpVtbl->GetOutput(
            Result.Value, DxcOutObject, KIidDxcBlob, reinterpret_cast<void**>(&ObjectBlob.Value), nullptr);
        if (GetObjectHr < 0 || Result.Value->LpVtbl->GetStatus(Result.Value, &Status) < 0 || Status < 0 ||
            !ObjectBlob.Value)
        {
            ComPtr<DxcBlobUtf8> ErrorBlob;
            Result.Value->LpVtbl->GetOutput(Result.Value, DxcOutErrors, KIidDxcBlobUtf8,
                                            reinterpret_cast<void**>(&ErrorBlob.Value), nullptr);
            if (ErrorBlob.Value && ErrorBlob.Value->LpVtbl->GetBufferSize(ErrorBlob.Value) > 0)
            {
                std::fprintf(stderr, "opendbc_shaderc: %s: %s\n", EntryPoint,
                             static_cast<const char*>(ErrorBlob.Value->LpVtbl->GetBufferPointer(ErrorBlob.Value)));
            }
            else
            {
                std::fprintf(stderr, "opendbc_shaderc: %s: DXC compilation failed\n", EntryPoint);
            }
            return false;
        }

        const auto* Bytes = static_cast<const Uint8*>(ObjectBlob.Value->LpVtbl->GetBufferPointer(ObjectBlob.Value));
        const std::size_t Size = ObjectBlob.Value->LpVtbl->GetBufferSize(ObjectBlob.Value);
        OutSpirv.assign(Bytes, Bytes + Size);
        return true;
    }

    bool InjectMetalViewId(std::string& Msl, std::string_view EntryName, SDL_ShaderCross_ShaderStage Stage)
    {
        const std::string_view Qualifier = Stage == SDL_SHADERCROSS_SHADERSTAGE_VERTEX ? "vertex " : "fragment ";
        const std::string CallToken = " " + std::string(EntryName) + "(";
        std::size_t OpenParen = std::string::npos;
        std::size_t SearchPos = 0;
        while (SearchPos < Msl.size())
        {
            const std::size_t QualPos = Msl.find(Qualifier, SearchPos);
            if (QualPos == std::string::npos)
            {
                break;
            }
            if (QualPos == 0 || Msl[QualPos - 1] == '\n' || Msl[QualPos - 1] == ' ')
            {
                const std::size_t LineEnd = Msl.find('\n', QualPos);
                const std::size_t BracePos = Msl.find('{', QualPos);
                const std::size_t EntryPos = Msl.find(CallToken, QualPos);
                if (EntryPos != std::string::npos && (LineEnd == std::string::npos || EntryPos < LineEnd) &&
                    (BracePos == std::string::npos || EntryPos < BracePos))
                {
                    OpenParen = EntryPos + CallToken.size() - 1;
                    break;
                }
            }
            SearchPos = QualPos + Qualifier.size();
        }
        if (OpenParen == std::string::npos)
        {
            return false;
        }

        int Depth = 0;
        std::size_t CloseParen = std::string::npos;
        for (std::size_t Index = OpenParen; Index < Msl.size(); ++Index)
        {
            if (Msl[Index] == '(')
            {
                ++Depth;
            }
            else if (Msl[Index] == ')')
            {
                --Depth;
                if (Depth == 0)
                {
                    CloseParen = Index;
                    break;
                }
            }
        }
        if (CloseParen == std::string::npos)
        {
            return false;
        }

        bool HasParams = false;
        for (std::size_t Index = OpenParen + 1; Index < CloseParen; ++Index)
        {
            if (!std::isspace(static_cast<unsigned char>(Msl[Index])))
            {
                HasParams = true;
                break;
            }
        }

        const std::size_t BodyStart = Msl.find('{', CloseParen);
        if (BodyStart == std::string::npos)
        {
            return false;
        }

        constexpr std::string_view Stub = "const uint gl_ViewIndex = 0;";
        const std::size_t StubPos = Msl.find(Stub, BodyStart);
        if (StubPos == std::string::npos || Msl.find(Stub, StubPos + Stub.size()) != std::string::npos)
        {
            return false;
        }

        Msl.replace(StubPos, Stub.size(), "const uint gl_ViewIndex = af_view_id;");
        const std::string_view Attribute = Stage == SDL_SHADERCROSS_SHADERSTAGE_VERTEX
                                               ? "uint af_view_id [[amplification_id]]"
                                               : "uint af_view_id [[render_target_array_index]]";
        Msl.insert(CloseParen, (HasParams ? ", " : "") + std::string(Attribute));

        if (Msl.find("spvViewMask") != std::string::npos)
        {
            return false;
        }
        if (Stage == SDL_SHADERCROSS_SHADERSTAGE_VERTEX &&
            Msl.find("[[render_target_array_index]]") != std::string::npos)
        {
            return false;
        }
        return true;
    }

    // Mirrors SDL_shadercross discrete graphics resource remapping while emitting Metal 3.0
    // Vertex Amplification ([[amplification_id]] in vertex, [[render_target_array_index]] in
    // fragment) instead of SPIRV-Cross's spvViewMask/instance_id emulation. Bindless set 4 is
    // strictly rejected.
    bool TranspileMultiviewMsl(const Uint8* Spirv, std::size_t SpirvSize, const char* EntryPoint,
                               SDL_ShaderCross_ShaderStage Stage, bool UsesViewIndex, std::string& OutMsl)
    {
        if (Stage != SDL_SHADERCROSS_SHADERSTAGE_VERTEX && Stage != SDL_SHADERCROSS_SHADERSTAGE_FRAGMENT)
        {
            std::fprintf(stderr, "opendbc_shaderc: %s: --multiview supports only vertex and fragment stages\n",
                         EntryPoint);
            return false;
        }

        spvc_context RawContext = nullptr;
        if (spvc_context_create(&RawContext) != SPVC_SUCCESS)
        {
            return false;
        }
        SpvcContext Context(RawContext);
        spvc_parsed_ir Ir = nullptr;
        spvc_compiler Compiler = nullptr;
        spvc_compiler_options Options = nullptr;
        const SpvExecutionModel Model =
            Stage == SDL_SHADERCROSS_SHADERSTAGE_VERTEX ? SpvExecutionModelVertex : SpvExecutionModelFragment;
        if (spvc_context_parse_spirv(Context.get(), reinterpret_cast<const SpvId*>(Spirv), SpirvSize / sizeof(SpvId),
                                     &Ir) != SPVC_SUCCESS ||
            spvc_context_create_compiler(Context.get(), SPVC_BACKEND_MSL, Ir, SPVC_CAPTURE_MODE_TAKE_OWNERSHIP,
                                         &Compiler) != SPVC_SUCCESS ||
            spvc_compiler_set_entry_point(Compiler, EntryPoint, Model) != SPVC_SUCCESS ||
            spvc_compiler_create_compiler_options(Compiler, &Options) != SPVC_SUCCESS)
        {
            std::fprintf(stderr, "opendbc_shaderc: %s: SPIRV-Cross setup failed: %s\n", EntryPoint,
                         spvc_context_get_last_error_string(Context.get()));
            return false;
        }

        spvc_compiler_options_set_uint(Options, SPVC_COMPILER_OPTION_MSL_VERSION, SPVC_MAKE_MSL_VERSION(3, 0, 0));
        spvc_compiler_options_set_bool(Options, SPVC_COMPILER_OPTION_MSL_MULTIVIEW, SPVC_FALSE);
        spvc_compiler_options_set_bool(Options, SPVC_COMPILER_OPTION_MSL_MULTIVIEW_LAYERED_RENDERING, SPVC_FALSE);

        spvc_resources Resources = nullptr;
        if (spvc_compiler_create_shader_resources(Compiler, &Resources) != SPVC_SUCCESS)
        {
            return false;
        }

        std::array<spvc_msl_resource_binding_2, 32> TextureBindings{};
        std::array<spvc_msl_resource_binding_2, 32> BufferBindings{};
        std::size_t NumTextureBindings = 0;
        std::size_t NumBufferBindings = 0;

        const auto AppendBindings = [&](const spvc_reflected_resource* List, std::size_t Start, std::size_t Count,
                                        bool IsBuffer, unsigned int SetA, unsigned int SetB)
        {
            auto& Target = IsBuffer ? BufferBindings : TextureBindings;
            auto& Total = IsBuffer ? NumBufferBindings : NumTextureBindings;
            for (std::size_t Index = Start; Index < Count; ++Index)
            {
                if (!spvc_compiler_has_decoration(Compiler, List[Index].id, SpvDecorationDescriptorSet) ||
                    !spvc_compiler_has_decoration(Compiler, List[Index].id, SpvDecorationBinding) ||
                    Total >= Target.size())
                {
                    return false;
                }
                const unsigned int Set =
                    spvc_compiler_get_decoration(Compiler, List[Index].id, SpvDecorationDescriptorSet);
                if (Set != SetA && Set != SetB)
                {
                    return false;
                }
                spvc_msl_resource_binding_2& Binding = Target[Total++];
                Binding = {};
                Binding.stage = Model;
                Binding.desc_set = Set;
                Binding.binding = spvc_compiler_get_decoration(Compiler, List[Index].id, SpvDecorationBinding);
                Binding.count = 1;
            }
            return true;
        };

        const spvc_reflected_resource* List = nullptr;
        std::size_t Count = 0;
        std::size_t NumSeparateSamplers = 0;
        if (spvc_resources_get_resource_list_for_type(Resources, SPVC_RESOURCE_TYPE_SAMPLED_IMAGE, &List, &Count) !=
            SPVC_SUCCESS)
        {
            return false;
        }
        if (Count == 0)
        {
            if (spvc_resources_get_resource_list_for_type(Resources, SPVC_RESOURCE_TYPE_SEPARATE_SAMPLERS, &List,
                                                          &NumSeparateSamplers) != SPVC_SUCCESS)
            {
                return false;
            }
            Count = NumSeparateSamplers;
        }
        if (!AppendBindings(List, 0, Count, false, 0, 2))
        {
            return false;
        }
        if (spvc_resources_get_resource_list_for_type(Resources, SPVC_RESOURCE_TYPE_STORAGE_IMAGE, &List, &Count) !=
                SPVC_SUCCESS ||
            !AppendBindings(List, 0, Count, false, 0, 2))
        {
            return false;
        }
        if (spvc_resources_get_resource_list_for_type(Resources, SPVC_RESOURCE_TYPE_SEPARATE_IMAGE, &List, &Count) !=
                SPVC_SUCCESS ||
            !AppendBindings(List, NumSeparateSamplers, Count, false, 0, 2))
        {
            return false;
        }
        if (spvc_resources_get_resource_list_for_type(Resources, SPVC_RESOURCE_TYPE_UNIFORM_BUFFER, &List, &Count) !=
                SPVC_SUCCESS ||
            !AppendBindings(List, 0, Count, true, 1, 3))
        {
            return false;
        }
        if (spvc_resources_get_resource_list_for_type(Resources, SPVC_RESOURCE_TYPE_STORAGE_BUFFER, &List, &Count) !=
                SPVC_SUCCESS ||
            !AppendBindings(List, 0, Count, true, 0, 2))
        {
            return false;
        }

        for (std::size_t Index = 0; Index < NumTextureBindings; ++Index)
        {
            TextureBindings[Index].msl_texture = TextureBindings[Index].binding;
            TextureBindings[Index].msl_sampler = TextureBindings[Index].binding;
            if (spvc_compiler_msl_add_resource_binding_2(Compiler, &TextureBindings[Index]) != SPVC_SUCCESS)
            {
                return false;
            }
        }

        unsigned int UniformBufferCount = 0;
        for (std::size_t Index = 0; Index < NumBufferBindings; ++Index)
        {
            if (BufferBindings[Index].desc_set == 1 || BufferBindings[Index].desc_set == 3)
            {
                ++UniformBufferCount;
            }
        }
        for (std::size_t Index = 0; Index < NumBufferBindings; ++Index)
        {
            if (BufferBindings[Index].desc_set == 1 || BufferBindings[Index].desc_set == 3)
            {
                BufferBindings[Index].msl_buffer = BufferBindings[Index].binding;
            }
            else
            {
                const unsigned int SlotOffset =
                    BufferBindings[Index].binding - static_cast<unsigned int>(NumTextureBindings);
                BufferBindings[Index].msl_buffer = UniformBufferCount + SlotOffset;
            }
            if (spvc_compiler_msl_add_resource_binding_2(Compiler, &BufferBindings[Index]) != SPVC_SUCCESS)
            {
                return false;
            }
        }

        const char* Translated = nullptr;
        if (spvc_compiler_install_compiler_options(Compiler, Options) != SPVC_SUCCESS ||
            spvc_compiler_compile(Compiler, &Translated) != SPVC_SUCCESS || Translated == nullptr)
        {
            std::fprintf(stderr, "opendbc_shaderc: %s: MSL compile failed: %s\n", EntryPoint,
                         spvc_context_get_last_error_string(Context.get()));
            return false;
        }

        const char* Cleansed = spvc_compiler_get_cleansed_entry_point_name(Compiler, EntryPoint, Model);
        if (Cleansed == nullptr)
        {
            return false;
        }

        OutMsl = Translated;
        if (UsesViewIndex)
        {
            if (!InjectMetalViewId(OutMsl, Cleansed, Stage))
            {
                std::fprintf(stderr, "opendbc_shaderc: %s: failed to inject Metal multiview attribute\n", EntryPoint);
                return false;
            }
        }
        else if (OutMsl.find("spvViewMask") != std::string::npos)
        {
            std::fprintf(stderr, "opendbc_shaderc: %s: unexpected spvViewMask in multiview MSL\n", EntryPoint);
            return false;
        }
        return true;
    }

    bool CompileStageStandard(const std::string& Source, const std::string& IncludeDirectory,
                              const std::string& OutputStem, const char* EntryPoint, SDL_ShaderCross_ShaderStage Stage)
    {
        SDL_ShaderCross_HLSL_Info Hlsl{};
        Hlsl.source = Source.c_str();
        Hlsl.entrypoint = EntryPoint;
        Hlsl.include_dir = IncludeDirectory.c_str();
        Hlsl.shader_stage = Stage;

        size_t SpirvSize = 0;
        SdlBuffer Spirv;
        Spirv.Value = SDL_ShaderCross_CompileSPIRVFromHLSL(&Hlsl, &SpirvSize);
        if (!Spirv.Value)
        {
            std::fprintf(stderr, "opendbc_shaderc: %s: %s\n", EntryPoint, SDL_GetError());
            return false;
        }

        SDL_ShaderCross_SPIRV_Info SpirvInfo{};
        SpirvInfo.bytecode = static_cast<const Uint8*>(Spirv.Value);
        SpirvInfo.bytecode_size = SpirvSize;
        SpirvInfo.entrypoint = EntryPoint;
        SpirvInfo.shader_stage = Stage;
        SdlBuffer Msl;
        Msl.Value = SDL_ShaderCross_TranspileMSLFromSPIRV(&SpirvInfo);
        if (!Msl.Value)
        {
            std::fprintf(stderr, "opendbc_shaderc: %s: MSL transpilation failed: %s\n", EntryPoint, SDL_GetError());
            return false;
        }

        const std::string Stem = OutputStem + "." + StageSuffix(Stage);
        return WriteBytes(Stem + ".spv", Spirv.Value, SpirvSize) &&
               WriteBytes(Stem + ".msl", Msl.Value, SDL_strlen(static_cast<const char*>(Msl.Value)));
    }

    bool CompileStageMultiview(const std::string& Source, const std::string& IncludeDirectory,
                               const std::string& SourceName, const std::string& OutputStem, const char* EntryPoint,
                               SDL_ShaderCross_ShaderStage Stage)
    {
        std::vector<Uint8> Spirv;
        if (!CompileSpirvInProcessDxc(Source, IncludeDirectory, SourceName, EntryPoint, Stage, Spirv))
        {
            return false;
        }

        bool UsesViewIndex = false;
        std::string CapabilityError;
        if (!ValidateSpirv(Spirv.data(), Spirv.size(), true, UsesViewIndex, CapabilityError))
        {
            std::fprintf(stderr, "opendbc_shaderc: %s: %s\n", EntryPoint, CapabilityError.c_str());
            return false;
        }

        std::string Msl;
        if (!TranspileMultiviewMsl(Spirv.data(), Spirv.size(), EntryPoint, Stage, UsesViewIndex, Msl))
        {
            return false;
        }

        const std::string Stem = OutputStem + "." + StageSuffix(Stage);
        return WriteBytes(Stem + ".spv", Spirv.data(), Spirv.size()) &&
               WriteBytes(Stem + ".msl", Msl.data(), Msl.size());
    }

    void PrintUsage()
    {
        std::fprintf(stderr, "usage: opendbc_shaderc [--multiview] [--only] <source.hlsl> [<default-stem>] "
                             "[--vert|--frag|--comp <entry> <stem> | <vertex-entry> <stem>]...\n");
    }
} // namespace

int main(int ArgumentCount, char** Arguments)
{
    bool Multiview = false;
    bool ExplicitOnly = false;
    int Index = 1;
    while (Index < ArgumentCount)
    {
        const std::string_view Flag(Arguments[Index]);
        if (Flag == "--multiview")
        {
            Multiview = true;
            ++Index;
        }
        else if (Flag == "--only")
        {
            ExplicitOnly = true;
            ++Index;
        }
        else
        {
            break;
        }
    }

    if (Index >= ArgumentCount)
    {
        PrintUsage();
        return 2;
    }

    const std::filesystem::path SourcePath = Arguments[Index++];
    std::vector<StageJob> Jobs;

    if (!ExplicitOnly)
    {
        if (Index >= ArgumentCount)
        {
            PrintUsage();
            return 2;
        }
        const std::string DefaultStem = Arguments[Index++];
        Jobs.push_back({"VSMain", DefaultStem, SDL_SHADERCROSS_SHADERSTAGE_VERTEX});
        Jobs.push_back({"PSMain", DefaultStem, SDL_SHADERCROSS_SHADERSTAGE_FRAGMENT});
    }

    while (Index < ArgumentCount)
    {
        const std::string_view Token(Arguments[Index]);
        SDL_ShaderCross_ShaderStage Stage = SDL_SHADERCROSS_SHADERSTAGE_VERTEX;
        if (Token == "--vert" || Token == "--frag" || Token == "--comp")
        {
            if (Token == "--frag")
            {
                Stage = SDL_SHADERCROSS_SHADERSTAGE_FRAGMENT;
            }
            else if (Token == "--comp")
            {
                Stage = SDL_SHADERCROSS_SHADERSTAGE_COMPUTE;
            }
            ++Index;
        }
        if (Index + 1 >= ArgumentCount)
        {
            PrintUsage();
            return 2;
        }
        Jobs.push_back({Arguments[Index], Arguments[Index + 1], Stage});
        Index += 2;
    }

    if (Jobs.empty())
    {
        PrintUsage();
        return 2;
    }

    std::string Source;
    if (!ReadText(SourcePath, Source))
    {
        std::fprintf(stderr, "opendbc_shaderc: cannot read %s\n", dbc::PathToUtf8(SourcePath).c_str());
        return 1;
    }
    if (!SDL_ShaderCross_Init())
    {
        std::fprintf(stderr, "opendbc_shaderc: SDL_shadercross initialization failed: %s\n", SDL_GetError());
        return 1;
    }

    const std::string IncludeDirectory = dbc::PathToUtf8(SourcePath.parent_path());
    const std::string SourceName = dbc::PathToUtf8(SourcePath.filename());
    bool Compiled = true;
    for (const StageJob& Job : Jobs)
    {
        if (Multiview)
        {
            Compiled = CompileStageMultiview(Source, IncludeDirectory, SourceName, Job.OutputStem,
                                             Job.EntryPoint.c_str(), Job.Stage);
        }
        else
        {
            Compiled =
                CompileStageStandard(Source, IncludeDirectory, Job.OutputStem, Job.EntryPoint.c_str(), Job.Stage);
        }
        if (!Compiled)
        {
            break;
        }
    }

    SDL_ShaderCross_Quit();
    return Compiled ? 0 : 1;
}
