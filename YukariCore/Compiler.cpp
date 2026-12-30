/*
 * PROJECT:    Yukari
 * FILE:       Compiler.cpp
 * PURPOSE:    Compiler loading, strict FXC compilation and DXBC reflection
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include "LoopRanges.h"
#include <Mile.Helpers.Base.h>
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <strsafe.h>

namespace
{
    struct CompilerModule
    {
        HMODULE ModuleHandle = nullptr;
        decltype(&::D3DCompile) Compile = nullptr;
        decltype(&::D3DReflect) Reflect = nullptr;
        IID ReflectionId = {};
    };

    HMODULE LoadCompilerLibrary(_In_z_ LPCWSTR Name, bool System)
    {
        constexpr DWORD Capacity = 32767;
        std::unique_ptr<wchar_t[]> Path(new (std::nothrow) wchar_t[Capacity]);
        if (!Path)
        {
            return nullptr;
        }
        DWORD Offset = 0;
        if (System)
        {
            Offset = ::GetSystemDirectoryW(Path.get(), Capacity);
            if (!Offset || Offset >= Capacity - 1)
            {
                return nullptr;
            }
            Path[Offset++] = L'\\';
        }
        else
        {
            auto Instance = Yukari::GetModuleInstance();
            if (!Instance)
            {
                return nullptr;
            }
            DWORD Length = ::GetModuleFileNameW(Instance, Path.get(), Capacity);
            if (!Length || Length >= Capacity)
            {
                return nullptr;
            }
            auto Separator = ::wcsrchr(Path.get(), L'\\');
            if (!Separator)
            {
                return nullptr;
            }
            Offset = static_cast<DWORD>(Separator + 1 - Path.get());
        }
        if (FAILED(::StringCchCopyW(Path.get() + Offset, Capacity - Offset,
            Name)))
        {
            return nullptr;
        }
        // Both candidates are absolute. Only dependencies use the search path.
        return ::MileLoadLibraryFromSystem32(Path.get());
    }

    CompilerModule LoadCompilerModule(_In_z_ LPCWSTR Name, REFIID ReflectionId)
    {
        for (bool System : { true, false })
        {
            HMODULE Module = ::LoadCompilerLibrary(Name, System);
            if (!Module)
            {
                continue;
            }
            CompilerModule Result;
            Result.ModuleHandle = Module;
            Result.Compile = reinterpret_cast<decltype(Result.Compile)>(
                ::GetProcAddress(Module, "D3DCompile"));
            Result.Reflect = reinterpret_cast<decltype(Result.Reflect)>(
                ::GetProcAddress(Module, "D3DReflect"));
            if (Result.Compile && Result.Reflect)
            {
                Result.ReflectionId = ReflectionId;
                Yukari::TraceModule("compiler", Module);
                return Result;
            }
            ::FreeLibrary(Module);
        }
        return {};
    }

    CompilerModule const& GetD3DCompilerModule()
    {
        // Never switch compiler or reflection ABI after a shader diagnostic.
        static CompilerModule const Cached = []() -> CompilerModule
        {
            auto Result = ::LoadCompilerModule(L"D3DCompiler_47.dll",
                __uuidof(ID3D11ShaderReflection));
#if defined(_M_IX86) || (defined(_M_X64) && !defined(_M_ARM64EC))
            if (!Result.ModuleHandle)
            {
                // Use only the reflection methods common to both ABIs.
                struct __declspec(uuid("0a233719-3960-4578-9d7c-203b8b1d9cc1"))
                    ID3D11ShaderReflection43;
                Result = ::LoadCompilerModule(L"D3DCompiler_43.dll",
                    __uuidof(ID3D11ShaderReflection43));
            }
#endif
            return Result;
        }();
        return Cached;
    }
}

// An equality inside a dynamic loop can make FXC propagate a constant
// outside a private array's bounds even for an unreachable iteration.
// Make the valid domain of the induction variable explicit (X3504).
static bool BoundIndex(std::string& Source, size_t Offset)
{
    auto Left = Source.find_first_of("[;\n", Offset);
    if (Left == std::string::npos || Source[Left] != '[')
    {
        return false;
    }
    auto Name = Source.substr(Offset, Left - Offset);
    auto Right = Source.find(']', Left);
    auto Index = Source.substr(Left + 1, Right - Left - 1);
    auto Identifier = "_0123456789abcdefghijklmnopqrstuvwxyz"
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    if (Name.empty() || Index.empty() || Right == std::string::npos ||
        Name.find_first_not_of(Identifier) != std::string::npos ||
        Index.find_first_not_of(Identifier) != std::string::npos ||
        Source.rfind("for (int " + Index + " = ", Offset) == std::string::npos)
    {
        return false;
    }
    auto Declaration = "int " + Name + "[";
    auto Start = Source.rfind(Declaration, Offset);
    if (Start == std::string::npos)
    {
        Declaration = "int4 " + Name + "[";
        Start = Source.rfind(Declaration, Offset);
        if (Start == std::string::npos)
        {
            return false;
        }
    }
    char* End = nullptr;
    auto Count = ::strtoul(Source.data() + Start + Declaration.size(), &End, 10);
    if (!Count || Count > 4096 || ::strncmp(End, "] = {", 5))
    {
        return false;
    }
    Source.replace(Left + 1, Index.size(), "clamp(" + Index + ", 0, " +
        std::to_string(Count - 1) + ")");
    Yukari::Trace("SM4 X3504 bounded private index length=%lu", Count);
    return true;
}

// FXC can validate a partially initialized temporary on an edge that
// copies several Phi values before breaking. Predicate only a simple
// tuple of copies, never stores, calls, discards or an alternate branch.
static bool PredicateExit(std::string& Source)
{
    std::string_view Code(Source);
    for (size_t I = 0; (I = Code.find("if (", I)) != Code.npos; I += 4)
    {
        auto Start = Code.rfind('\n', I);
        auto Open = Code.find_first_of("{};", I);
        if (Start == Code.npos || Code.find_first_not_of(" \t", Start + 1) != I ||
            Open == Code.npos || Code[Open] != '{')
        {
            continue;
        }
        auto End = Code.find_first_of("{}", Open + 1);
        if (End == Code.npos || Code[End] != '}')
        {
            continue;
        }
        auto After = Code.find_first_not_of(" \t\n", End + 1);
        if (After == Code.npos || Code.substr(After).starts_with("else"))
        {
            continue;
        }
        auto At = Code.find_first_not_of(" \t\n", Open + 1);
        unsigned Copies = 0;
        while (At < End)
        {
            auto Stop = Code.find(';', At);
            if (Stop >= End)
            {
                break;
            }
            auto Line = Code.substr(At, Stop - At);
            At = Code.find_first_not_of(" \t\n", Stop + 1);
            if (Line == "break" && At == End && Copies > 1)
            {
                Source.insert(I, "[flatten] ");
                Yukari::Trace("FXC predicate loop exit copies=%u", Copies);
                return true;
            }
            auto Assign = Line.find(" = ");
            if (Assign == Line.npos ||
                !Yukari::FragmentLoops::Token(Line.substr(0, Assign)) ||
                !Yukari::FragmentLoops::Token(Line.substr(Assign + 3)))
            {
                break;
            }
            ++Copies;
        }
    }
    return false;
}

static bool RequestLoopHint(std::string& Source, char const* Diagnostic)
{
    if (::strstr(Diagnostic, "error X8000: Validation Error: source component") &&
        ::strstr(Diagnostic, "not initialized") &&
        Source.find("void frag_main()") != std::string::npos &&
        Source.find("[flatten]") == std::string::npos &&
        PredicateExit(Source))
    {
        return true;
    }
    // In pure fragment code FXC can cycle while optimizing a conditional
    // array assignment, or lose the fall-through return of a helper. Try
    // predication without changing the compiler flags or suppressing /WX.
    if ((::strstr(Diagnostic, "optimization did not converge") ||
        ::strstr(Diagnostic, "error X4000:")) &&
        Source.find("void frag_main()") != std::string::npos &&
        Source.find("[flatten]") == std::string::npos &&
        Source.find("discard") == std::string::npos &&
        Source.find(".Sample") == std::string::npos &&
        Source.find("YukariFragmentRecord") == std::string::npos)
    {
        size_t At = 0;
        bool Changed = false;
        while ((At = Source.find("\n    if (", At)) != std::string::npos)
        {
            At += 5;
            Source.insert(At, "[flatten] ");
            Changed = true;
        }
        if (Changed)
        {
            Yukari::Trace("FXC predicate pure fragment branches");
            return true;
        }
    }
    // Specialization can reduce a loop to zero or one iterations (X3557).
    char const Prefix[] = "): error X3557: loop only executes for ";
    auto Marker = ::strstr(Diagnostic, Prefix);
    bool Dynamic = false;
    bool Empty = false;
    if (!Marker)
    {
        Marker = ::strstr(Diagnostic, "): error X3557: loop doesn't seem to do "
            "anything, forcing loop to unroll");
        Empty = Marker != nullptr;
        if (!Empty)
        {
            Marker = ::strstr(Diagnostic,
                "): error X3504: array index out of bounds");
            if (!Marker)
            {
                return false;
            }
            Dynamic = true;
        }
    }
    else if ((Marker[sizeof(Prefix) - 1] != '0' &&
        Marker[sizeof(Prefix) - 1] != '1') ||
        ::strncmp(Marker + sizeof(Prefix), " iteration(s)", 13))
    {
        return false;
    }
    auto Position = Marker;
    while (Position != Diagnostic && Position[-1] != '(')
    {
        --Position;
    }
    char* End = nullptr;
    unsigned long Line = ::strtoul(Position, &End, 10);
    if (Position == Diagnostic || !Line || *End != ',')
    {
        return false;
    }
    size_t Offset = 0;
    for (unsigned long N = 1; N < Line; ++N)
    {
        Offset = Source.find('\n', Offset);
        if (Offset == std::string::npos)
        {
            return false;
        }
        ++Offset;
    }
    if (Dynamic)
    {
        unsigned long Column = ::strtoul(End + 1, &End, 10);
        return Column && Column <= Source.size() - Offset &&
            ::BoundIndex(Source, Offset + Column - 1);
    }
    Offset = Source.find_first_not_of(" \t", Offset);
    // FXC points at the closing condition of a do-while. The attribute
    // belongs on its matching do, not on the condition or an inner loop.
    if (Offset != std::string::npos && !Source.compare(Offset, 7, "} while"))
    {
        uint32_t Depth = 1;
        while (Offset && Depth)
        {
            --Offset;
            Depth += Source[Offset] == '}';
            Depth -= Source[Offset] == '{';
        }
        if (Depth || !Offset)
        {
            return false;
        }
        auto Last = Source.find_last_not_of(" \t\r\n", Offset - 1);
        if (!Last || Last == std::string::npos ||
            Source.compare(Last - 1, 2, "do"))
        {
            return false;
        }
        Offset = Source.find_first_not_of(" \t", Source.rfind('\n', Last) + 1);
    }
    if (Offset == std::string::npos || (Source.compare(Offset, 5, "for (") &&
        Source.compare(Offset, 7, "while (") &&
        Source.compare(Offset, 3, "do\n")))
    {
        return false;
    }
    Source.insert(Offset, "[unroll] ");
    Yukari::Trace("SM4 X3557 iterations=%c line=%lu explicit unroll",
        Empty ? '?' : Marker[sizeof(Prefix) - 1], Line);
    return true;
}

// Reflection counts indexable temporaries, but does not give their sizes.
// Inspect the actual token stream, including the bytecode on cache hits.
// Optimized-away arrays are not evidence of materialized shared storage.
static void TraceRegisters(ID3DBlob* Code, char const* Target, uint32_t Rows)
{
    // The optional SDK token-format headers are not installed with every
    // Windows SDK. Only decode the instructions used by this trace.
    constexpr uint32_t BitwiseAnd = 1;
    constexpr uint32_t SlopeX = 11;
    constexpr uint32_t SlopeY = 12;
    constexpr uint32_t Divide = 14;
    constexpr uint32_t FloatToUint = 28;
    constexpr uint32_t LoadMultisample = 46;
    constexpr uint32_t Loop = 48;
    constexpr uint32_t SampleGradient = 73;
    constexpr uint32_t CustomData = 53;
    constexpr uint32_t Move = 54;
    constexpr uint32_t DeclareInput = 95;
    constexpr uint32_t DeclarePixelInput = 98;
    constexpr uint32_t InputCoverageMask = 35;
    constexpr uint32_t FineX = 123;
    constexpr uint32_t FineY = 125;
    constexpr uint32_t DeclareIndexableTemp = 105;
    constexpr uint32_t DeclareSharedRaw = 159;
    constexpr uint32_t DeclareSharedStructured = 160;
    constexpr uint32_t LoadTyped = 163;
    constexpr uint32_t LoadRaw = 165;
    constexpr uint32_t LoadStructured = 167;
    constexpr uint32_t Extended = 1u << 31;
    // Non-extended register with an immediate 32-bit first index.
    auto Register = [](uint32_t Token, uint32_t Type, uint32_t Dimensions)
    {
        return !(Token & Extended) && ((Token >> 12) & 255) == Type &&
            ((Token >> 20) & 3) == Dimensions && ((Token >> 22) & 7) == 0;
    };
    auto Temporary = [Register](uint32_t Token)
    {
        return Register(Token, 0, 1);
    };
    auto Data = static_cast<uint32_t const*>(Code->GetBufferPointer());
    auto Size = Code->GetBufferSize() / sizeof(uint32_t);
    if (Size < 8 || ::memcmp(Data, "DXBC", 4) ||
        Data[7] > Size - 8)
    {
        return;
    }
    for (uint32_t N = 0; N < Data[7]; ++N)
    {
        auto Offset = Data[8 + N] / 4;
        if (Offset > Size - 4 || (::memcmp(Data + Offset, "SHDR", 4) &&
            ::memcmp(Data + Offset, "SHEX", 4)))
        {
            continue;
        }
        auto Words = Data + Offset + 2;
        auto Count = Words[1];
        if (Count > Size - Offset - 2 || Count != Data[Offset + 1] / 4)
        {
            return;
        }
        uint32_t Bank = UINT32_MAX;
        uint32_t Banks = 0;
        uint32_t SampleLoads = 0;
        uint32_t Loops = 0;
        uint32_t StorageLoads = 0;
        uint32_t StorageStores = 0;
        uint32_t Slopes[2] = {};
        uint32_t Gradients = 0;
        bool Conversion = false;
        bool Mask = false;
        bool Division = false;
        uint32_t Reads = 0;
        uint32_t Writes = 0;
        for (uint32_t I = 2; I < Count;)
        {
            auto Op = Words[I] & 0x7ff;
            auto Length = (Words[I] >> 24) & 0x7f;
            if (Op == CustomData && I + 1 < Count)
            {
                Length = Words[I + 1];
            }
            if (!Length || Length > Count - I)
            {
                return;
            }
            // Coverage input has its own operand, not an ordinary v#
            // signature parameter. Inspect the actual compiled instruction.
            if ((Op == DeclareInput || Op == DeclarePixelInput) &&
                Length == 2 &&
                ((Words[I + 1] >> 12) & 255) == InputCoverageMask)
            {
                Yukari::Trace("DXBC %s input=SV_Coverage", Target);
            }
            SampleLoads += Op == LoadMultisample;
            Loops += Op == Loop;
            StorageLoads += Op == LoadTyped || Op == LoadRaw ||
                Op == LoadStructured;
            StorageStores += Op == LoadTyped + 1 || Op == LoadRaw + 1 ||
                Op == LoadStructured + 1;
            Slopes[0] += Op == SlopeX;
            Slopes[1] += Op == SlopeY;
            Gradients += Op == SampleGradient;
            Conversion |= Op == FloatToUint;
            Mask |= Op == BitwiseAnd;
            Division |= Op == Divide;
            if (Op == FineX || Op == FineY)
            {
                Yukari::Trace("DXBC %s derivative=%s", Target,
                    Op == FineX ? "ddx_fine" : "ddy_fine");
            }
            if ((Op == DeclareSharedRaw && Length == 4) ||
                (Op == DeclareSharedStructured && Length == 5))
            {
                auto Bytes = Words[I + 3];
                if (Op == DeclareSharedStructured)
                {
                    Bytes *= Words[I + 4];
                }
                Yukari::Trace("DXBC %s shared=g%u bytes=%u", Target,
                    Words[I + 2], Bytes);
            }
            if (Op == DeclareIndexableTemp && Length == 4)
            {
                Yukari::Trace("DXBC %s indexable=x%u rows=%u components=%u",
                    Target, Words[I + 1], Words[I + 2], Words[I + 3]);
                if (Words[I + 2] == Rows && Words[I + 3] == 4)
                {
                    Bank = Words[I + 1];
                    ++Banks;
                }
            }
            // Count only unambiguous MOVs between a temporary and a
            // relatively indexed bank. Constant array initialization is
            // not evidence of dynamic addressing or data consumption.
            if (Banks == 1 && Op == Move && (Length == 7 || Length == 8) &&
                !(Words[I] & Extended))
            {
                bool Load = Temporary(Words[I + 1]);
                auto P = Words + I + (Load ? 3 : 1);
                // x#[] has type 3 and a relative (2) or immediate +
                // relative (3) second index, depending on the MOV length.
                auto Index = (P[0] >> 25) & 7;
                if (Register(P[0], 3, 2) && P[1] == Bank &&
                    Index == (Length == 7 ? 2u : 3u) &&
                    Temporary(P[Length - 5]) &&
                    (Load || Temporary(Words[I + Length - 2])))
                {
                    Reads += Load;
                    Writes += !Load;
                }
            }
            I += Length;
        }
        if (Loops && !::strncmp(Target, "ps_", 3))
        {
            Yukari::Trace("DXBC %s loops=%u", Target, Loops);
        }
        if (StorageStores && !::strcmp(Target, "cs_5_0"))
        {
            Yukari::Trace("DXBC %s storageLoads=%u storageStores=%u", Target,
                StorageLoads, StorageStores);
        }
        if (SampleLoads)
        {
            Yukari::Trace("DXBC %s ld_ms=%u", Target, SampleLoads);
        }
        // Report the actual SM4 instructions separately from SM5's native
        // fine opcodes. Plane slopes by themselves are not a fine result.
        if ((Slopes[0] || Slopes[1]) && Conversion && Mask)
        {
            Yukari::Trace("DXBC %s ddx=%u ddy=%u ftou=1 and=1 div=%u "
                "sample_d=%u", Target, Slopes[0], Slopes[1],
                Division ? 1u : 0u, Gradients);
        }
        if (Banks == 1 && Reads && Writes)
        {
            Yukari::Trace("DXBC %s bank=x%u relativeMoves read=%u write=%u",
                Target, Bank, Reads, Writes);
        }
        return;
    }
}

static VkResult Compile(
    Yukari::NativeDevice const& Native,
    _In_ VkShaderStageFlagBits Stage,
    VkPipeline_T const* Pipeline,
    _In_reads_bytes_(Length) char const* Source,
    _In_ size_t Length,
    Yukari::ComPtr<ID3DBlob>& Code)
{
    bool Independent = Stage == VK_SHADER_STAGE_COMPUTE_BIT &&
        Native.Compute == Yukari::ComputeMode::IndependentVertices;
    bool Vertex = Independent || Stage == VK_SHADER_STAGE_VERTEX_BIT;
    bool Pixel = Stage == VK_SHADER_STAGE_FRAGMENT_BIT;
    bool Geometry = Stage == VK_SHADER_STAGE_GEOMETRY_BIT;
    auto Model = Native.Options.ShaderModel();
    auto Target = Native.Options.Profile(Vertex ? VK_SHADER_STAGE_VERTEX_BIT :
        Stage);
    auto const& Compiler = ::GetD3DCompilerModule();
    if (!Compiler.ModuleHandle)
    {
        Yukari::Trace("D3DCompile %s failed: no compatible compiler", Target);
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    Yukari::ComPtr<ID3DBlob> Errors;
    // The only populated input is a full-source, same-device cache hit.
    HRESULT Result = S_OK;
    std::string Annotated;
    for (uint32_t Attempt = 0; !Code; ++Attempt)
    {
        Result = Compiler.Compile(
            Source,
            Length,
            nullptr,
            nullptr,
            nullptr,
            Independent ? "YukariInvoke" : "main",
            Target,
            D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS |
                D3DCOMPILE_OPTIMIZATION_LEVEL3,
            0,
            Code.ReleaseAndGetAddressOf(),
            Errors.ReleaseAndGetAddressOf());
        if (SUCCEEDED(Result) || !Errors || Attempt >= 8)
        {
            break;
        }
        if (!Attempt)
        {
            Annotated.assign(Source, Length);
        }
        if (!::RequestLoopHint(Annotated,
            static_cast<char const*>(Errors->GetBufferPointer())))
        {
            break;
        }
        Source = Annotated.data();
        Length = Annotated.size();
        Code.Reset();
    }
    if (FAILED(Result) || !Code)
    {
        char const* Message = Errors ?
            static_cast<char const*>(Errors->GetBufferPointer()) : "";
        if (Pipeline && Pipeline->CanStripe && !Pipeline->Workers &&
            ::strstr(Message, "error X4714: sum of temp registers"))
        {
            Yukari::Trace("SM4 X4714 retry with independent worker stripes");
            return VK_INCOMPLETE;
        }
        Yukari::Trace("D3DCompile %s failed: 0x%08lX %s", Target, Result, Message);
        return Result == E_OUTOFMEMORY ? VK_ERROR_OUT_OF_HOST_MEMORY :
            VK_ERROR_FEATURE_NOT_PRESENT;
    }

    // D3DCompiler's DXBC reflection interface needs no D3D11 device.
    Yukari::ComPtr<ID3D11ShaderReflection> Reflection;
    Result = Compiler.Reflect(
        Code->GetBufferPointer(),
        Code->GetBufferSize(),
        Compiler.ReflectionId,
        reinterpret_cast<void**>(Reflection.GetAddressOf()));
    D3D11_SHADER_DESC Description = {};
    UINT Type = Vertex ? D3D11_SHVER_VERTEX_SHADER :
        Pixel ? D3D11_SHVER_PIXEL_SHADER : Geometry ?
        D3D11_SHVER_GEOMETRY_SHADER : D3D11_SHVER_COMPUTE_SHADER;
    if (FAILED(Result) || !Reflection ||
        FAILED(Reflection->GetDesc(&Description)) ||
        D3D11_SHVER_GET_TYPE(Description.Version) != Type ||
        D3D11_SHVER_GET_MAJOR(Description.Version) != Model / 10 ||
        D3D11_SHVER_GET_MINOR(Description.Version) != Model % 10)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    if (Pixel || (Pipeline && Pipeline->NativeGroups) ||
        ((Geometry || (!Vertex && Pipeline)) && Description.TempArrayCount))
    {
        auto Rows = Pipeline ? Pipeline->SharedRows : 0;
        ::TraceRegisters(Code.Get(), Target, Rows ? Rows : 1024);
    }
    if (!Pipeline)
    {
        if (Pixel)
        {
            if (Model < 50)
            {
                for (UINT I = 0; I < Description.BoundResources; ++I)
                {
                    D3D11_SHADER_INPUT_BIND_DESC Binding = {};
                    if (FAILED(Reflection->GetResourceBindingDesc(I, &Binding)))
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    if (Binding.Type == D3D_SIT_TEXTURE &&
                        Binding.BindPoint == Yukari::CoverageSlot &&
                        Binding.Dimension == D3D_SRV_DIMENSION_TEXTURE2DMS &&
                        !::strcmp(Binding.Name, "YukariRasterMask"))
                    {
                        Yukari::Trace("DXBC %s raster mask=t%u samples=%u",
                            Target, Binding.BindPoint, Binding.NumSamples);
                    }
                }
            }
            if (Description.TextureCompInstructions)
            {
                Yukari::Trace("DXBC %s comparison samples=%u", Target,
                    Description.TextureCompInstructions);
            }
            for (UINT I = 0; I < Description.InputParameters +
                Description.OutputParameters; ++I)
            {
                D3D11_SIGNATURE_PARAMETER_DESC Parameter = {};
                bool Input = I < Description.InputParameters;
                auto Status = Input ? Reflection->GetInputParameterDesc(I,
                    &Parameter) : Reflection->GetOutputParameterDesc(
                        I - Description.InputParameters, &Parameter);
                if (FAILED(Status))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                if (Input && Parameter.SystemValueType == D3D_NAME_POSITION &&
                    Parameter.ReadWriteMask)
                {
                    Yukari::Trace("DXBC %s position mask=%u", Target,
                        Parameter.ReadWriteMask);
                }
                if (Parameter.SystemValueType == D3D_NAME_COVERAGE ||
                    Parameter.SystemValueType == D3D_NAME_SAMPLE_INDEX)
                {
                    Yukari::Trace("DXBC %s %s=%s", Target,
                        Input ? "input" : "output", Parameter.SemanticName);
                }
            }
        }
        Yukari::Trace("Graphics profile=%s verified bindings=%u",
            Target, Description.BoundResources);
        return VK_SUCCESS;
    }
    bool Output = false;
    uint32_t Uavs = 0;
    for (UINT N = 0; N < Description.BoundResources; ++N)
    {
        D3D11_SHADER_INPUT_BIND_DESC Binding = {};
        if (FAILED(Reflection->GetResourceBindingDesc(N, &Binding)) ||
            Binding.BindCount != 1)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        if (Binding.Type == D3D_SIT_CBUFFER &&
            ((Pipeline->ComputePush && Binding.BindPoint == Yukari::PushSlot) ||
                (Binding.BindPoint >= Yukari::FirstUniform &&
                    Binding.BindPoint - Yukari::FirstUniform <
                        Pipeline->UniformCount) ||
                (!Binding.BindPoint && !::strcmp(Binding.Name, "YukariGrid"))))
        {
            auto Block = Reflection->GetConstantBufferByName(Binding.Name);
            D3D11_SHADER_BUFFER_DESC Layout = {};
            if (!Block || FAILED(Block->GetDesc(&Layout)))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (!Binding.BindPoint && Layout.Size > 16)
            {
                auto Field = Block->GetVariableByName("YukariWritable");
                D3D11_SHADER_VARIABLE_DESC Info = {};
                if (!Field || FAILED(Field->GetDesc(&Info)) ||
                    Info.StartOffset != offsetof(Yukari::DispatchInfo,
                        Writable) || Info.Size != sizeof(uint32_t))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Yukari::Trace("DXBC %s grid=b0 bytes=%u writable=%u used=%u",
                    Target, Layout.Size, Info.StartOffset,
                    (Info.uFlags & D3D_SVF_USED) ? 1u : 0u);
            }
            else if (Binding.BindPoint && Binding.BindPoint != Yukari::PushSlot)
            {
                Yukari::Trace("DXBC %s uniform=b%u bytes=%u", Target,
                    Binding.BindPoint, Layout.Size);
            }
            continue;
        }
        if (Binding.Type == D3D_SIT_TEXTURE &&
            Binding.Dimension == D3D_SRV_DIMENSION_BUFFER &&
            Binding.BindPoint < Pipeline->InputCount)
        {
            Yukari::Trace("DXBC %s words=t%u", Target, Binding.BindPoint);
            continue;
        }
        if (Binding.Type == D3D_SIT_TEXTURE &&
            Binding.Dimension == D3D_SRV_DIMENSION_BUFFER &&
            Binding.ReturnType == D3D_RETURN_TYPE_UINT &&
            Binding.BindPoint >= Yukari::FirstStoragePage)
        {
            auto Index = Binding.BindPoint - Yukari::FirstStoragePage;
            auto Slot = Index / Yukari::ExtraPages;
            auto Page = Index % Yukari::ExtraPages + 1;
            auto Name = "YukariData" + std::to_string(Slot) + "Page" +
                std::to_string(Page);
            if (Slot >= Pipeline->InputCount ||
                Slot >= Yukari::BindingCount ||
                Pipeline->Inputs[Slot].Image ||
                Name != Binding.Name)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            Yukari::Trace(
                "DXBC %s page=%u words=t%u",
                Target,
                Page,
                Binding.BindPoint);
            continue;
        }
        if (Pipeline->CheckpointWords && Binding.Type == D3D_SIT_TEXTURE &&
            Binding.BindPoint == Yukari::CheckpointSlot &&
            Binding.Dimension == (Geometry ? D3D_SRV_DIMENSION_TEXTURE2D :
                D3D_SRV_DIMENSION_BUFFER) &&
            Binding.ReturnType == D3D_RETURN_TYPE_UINT &&
            !::strcmp(Binding.Name, "YukariSnapshot"))
        {
            Yukari::Trace("DXBC %s checkpoint=t%u", Target, Binding.BindPoint);
            continue;
        }
        if ((Pipeline->PointMask || Pipeline->ViewTable) &&
            Binding.Type == D3D_SIT_TEXTURE &&
            Binding.BindPoint == Yukari::PointSlot &&
            Binding.Dimension == D3D_SRV_DIMENSION_BUFFER &&
            Binding.ReturnType == D3D_RETURN_TYPE_UINT &&
            !::strcmp(Binding.Name, "YukariPointStates"))
        {
            Yukari::Trace("DXBC %s point states=t%u", Target,
                Binding.BindPoint);
            continue;
        }
        if (Binding.Type == D3D_SIT_TEXTURE &&
            Binding.BindPoint >= Yukari::FirstTexture &&
            Binding.BindPoint - Yukari::FirstTexture < Pipeline->SampleCount)
        {
            auto Slot = Binding.BindPoint - Yukari::FirstTexture;
            auto View = Pipeline->Dimensions[Slot];
            auto Expected = View == VK_IMAGE_VIEW_TYPE_2D ?
                D3D_SRV_DIMENSION_TEXTURE2D : View == VK_IMAGE_VIEW_TYPE_3D ?
                D3D_SRV_DIMENSION_TEXTURE3D : View == VK_IMAGE_VIEW_TYPE_1D ?
                D3D_SRV_DIMENSION_TEXTURE1D : View == VK_IMAGE_VIEW_TYPE_CUBE ?
                D3D_SRV_DIMENSION_TEXTURECUBE : View ==
                VK_IMAGE_VIEW_TYPE_CUBE_ARRAY ?
                D3D_SRV_DIMENSION_TEXTURECUBEARRAY :
                View == VK_IMAGE_VIEW_TYPE_1D_ARRAY ?
                D3D_SRV_DIMENSION_TEXTURE1DARRAY :
                View == VK_IMAGE_VIEW_TYPE_2D_ARRAY ?
                D3D_SRV_DIMENSION_TEXTURE2DARRAY : D3D_SRV_DIMENSION_BUFFER;
            if (Pipeline->SamplePlanes & (uint64_t(1) << Slot))
            {
                Expected = D3D_SRV_DIMENSION_TEXTURE2DARRAY;
            }
            else if (Pipeline->Multisampled & (1u << Slot))
            {
                Expected = View == VK_IMAGE_VIEW_TYPE_2D ?
                    D3D_SRV_DIMENSION_TEXTURE2DMS :
                    D3D_SRV_DIMENSION_TEXTURE2DMSARRAY;
            }
            if ((View == VK_IMAGE_VIEW_TYPE_CUBE ||
                View == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) &&
                ((Pipeline->FaceViews & (uint64_t(1) << Slot)) ||
                    Binding.ReturnType == D3D_RETURN_TYPE_SINT ||
                    Binding.ReturnType == D3D_RETURN_TYPE_UINT))
            {
                Expected = D3D_SRV_DIMENSION_TEXTURE2DARRAY;
            }
            if (Binding.Dimension != Expected)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            Yukari::Trace("DXBC %s texture=t%u dimension=%u", Target,
                Binding.BindPoint, Binding.Dimension);
            continue;
        }
        if (Binding.Type == D3D_SIT_SAMPLER &&
            Binding.BindPoint < Pipeline->SamplerCount)
        {
            Yukari::Trace("DXBC %s sampler=s%u", Target, Binding.BindPoint);
            continue;
        }
        if (Pipeline->NativeGroups && !Vertex && Model == 50 &&
            Binding.Type == D3D_SIT_UAV_RWBYTEADDRESS &&
            Binding.BindPoint <= Pipeline->AliasCount && Binding.BindPoint < 8)
        {
            auto Name = "YukariUav" + std::to_string(Binding.BindPoint);
            uint32_t Bit = 1u << Binding.BindPoint;
            if ((Uavs & Bit) || Name != Binding.Name)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            Uavs |= Bit;
            Output = true;
            continue;
        }
        if (!Vertex && Pipeline->Storage && !Output && !Binding.BindPoint &&
            Binding.Type == D3D_SIT_UAV_RWBYTEADDRESS &&
            !::strcmp(Binding.Name, "YukariOutput"))
        {
            Output = true;
            continue;
        }
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    if (Geometry)
    {
        Yukari::Trace("Graphics profile=%s verified bindings=%u",
            Target, Description.BoundResources);
        return VK_SUCCESS;
    }
    if (!Vertex && Pipeline->Storage != Output)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    if (!Vertex)
    {
        UINT X = 0;
        UINT Y = 0;
        UINT Z = 0;
        UINT Threads = Reflection->GetThreadGroupSize(&X, &Y, &Z);
        bool Serial = Pipeline->GroupPhases && !Pipeline->CheckpointWords;
        auto Width = Pipeline->Workers ? Pipeline->Workers :
            Serial ? Pipeline->SubgroupThreads : Pipeline->LocalSizeX;
        auto Depth = Model == 50 && !Pipeline->Workers && !Serial ?
            Pipeline->LocalSizeZ : 1u;
        auto Height = Pipeline->Workers || Serial ? 1u :
            Pipeline->LocalSizeY * Pipeline->LocalSizeZ / Depth;
        if (!Threads || Threads > Native.Options.GroupSize() || Z != Depth ||
            X != Width || Y != Height)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        if (Pipeline->NativeGroups)
        {
            if (Uavs != (2u << Pipeline->AliasCount) - 1)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            // FXC can eliminate an entire groupshared exchange, including
            // its synchronization. Use the ordered program rather than rely
            // on inter-invocation ordering that we cannot verify in DXBC.
            if (Threads > 1 &&
                Pipeline->NativeSharedAtomics &&
                !Description.cInterlockedInstructions)
            {
                Yukari::Trace("SM5 shared atomics removed: GPU replay");
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            Yukari::Trace("DXBC %s threads=%u,%u,%u uavMask=%u "
                "barriers=%u interlocked=%u", Target, X, Y, Z, Uavs,
                Description.cBarrierInstructions,
                Description.cInterlockedInstructions);
        }
    }
    return VK_SUCCESS;
}

VkResult Yukari::CompileShader(
    NativeDevice const& Native,
    VkShaderStageFlagBits Stage,
    VkPipeline_T const& Pipeline,
    _In_reads_bytes_(Length) char const* Source,
    _In_ size_t Length,
    ComPtr<ID3DBlob>& Code)
{
    if (Native.Compute == ComputeMode::Unavailable)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    return ::Compile(Native, Stage, &Pipeline, Source, Length, Code);
}

VkResult Yukari::CompileGraphicsShader(
    NativeDevice const& Native,
    VkShaderStageFlagBits Stage,
    _In_reads_bytes_(Length) char const* Source,
    _In_ size_t Length,
    ComPtr<ID3DBlob>& Code)
{
    return ::Compile(Native, Stage, nullptr, Source, Length, Code);
}
