/*
 * PROJECT:    Yukari
 * FILE:       Compiler.cpp
 * PURPOSE:    Strict SM4.0 compilation and DXBC reflection
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include "CompilerLoader.h"
#include <d3d11TokenizedProgramFormat.hpp>
#include <cstdlib>
#include <cstring>
#include <string>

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

static bool RequestLoopHint(std::string& Source, char const* Diagnostic)
{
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
        uint32_t Reads = 0;
        uint32_t Writes = 0;
        auto Temporary = [](uint32_t Operand)
        {
            return !DECODE_IS_D3D10_SB_OPERAND_EXTENDED(Operand) &&
                DECODE_D3D10_SB_OPERAND_TYPE(Operand) ==
                    D3D10_SB_OPERAND_TYPE_TEMP &&
                DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(Operand) ==
                    D3D10_SB_OPERAND_INDEX_1D &&
                DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, Operand) ==
                    D3D10_SB_OPERAND_INDEX_IMMEDIATE32;
        };
        for (uint32_t I = 2; I < Count;)
        {
            auto Op = DECODE_D3D10_SB_OPCODE_TYPE(Words[I]);
            auto Length = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(
                Words[I]);
            if (Op == D3D10_SB_OPCODE_CUSTOMDATA && I + 1 < Count)
            {
                Length = Words[I + 1];
            }
            if (!Length || Length > Count - I)
            {
                return;
            }
            if (Op == D3D10_SB_OPCODE_DCL_INDEXABLE_TEMP && Length == 4)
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
            if (Banks == 1 && Op == D3D10_SB_OPCODE_MOV &&
                (Length == 7 || Length == 8) &&
                !DECODE_IS_D3D10_SB_OPCODE_EXTENDED(Words[I]))
            {
                bool Load = Temporary(Words[I + 1]);
                auto P = Words + I + (Load ? 3 : 1);
                auto Index = DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(1,
                    P[0]);
                if (!DECODE_IS_D3D10_SB_OPERAND_EXTENDED(P[0]) &&
                    DECODE_D3D10_SB_OPERAND_TYPE(P[0]) ==
                        D3D10_SB_OPERAND_TYPE_INDEXABLE_TEMP &&
                    DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(P[0]) ==
                        D3D10_SB_OPERAND_INDEX_2D &&
                    DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, P[0]) ==
                        D3D10_SB_OPERAND_INDEX_IMMEDIATE32 && P[1] == Bank &&
                    Index == (Length == 7 ? D3D10_SB_OPERAND_INDEX_RELATIVE :
                        D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE) &&
                    Temporary(P[Length - 5]) &&
                    (Load || Temporary(Words[I + Length - 2])))
                {
                    Reads += Load;
                    Writes += !Load;
                }
            }
            I += Length;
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
    _In_ VkShaderStageFlagBits Stage,
    _In_ bool Independent,
    VkPipeline_T const* Pipeline,
    _In_reads_bytes_(Length) char const* Source,
    _In_ size_t Length,
    Yukari::ComPtr<ID3DBlob>& Code)
{
    bool Vertex = Independent || Stage == VK_SHADER_STAGE_VERTEX_BIT;
    bool Pixel = Stage == VK_SHADER_STAGE_FRAGMENT_BIT;
    bool Geometry = Stage == VK_SHADER_STAGE_GEOMETRY_BIT;
    char const* Target = Vertex ? "vs_4_0" : Pixel ? "ps_4_0" :
        Geometry ? "gs_4_0" : "cs_4_0";
    Yukari::ComPtr<ID3DBlob> Errors;
    // The only populated input is a full-source, same-device cache hit.
    HRESULT Result = S_OK;
    std::string Annotated;
    for (uint32_t Attempt = 0; !Code; ++Attempt)
    {
        Result = ::YukariD3DCompile(
            Source,
            Length,
            Independent ? "YukariInvoke" : "main",
            Target,
            D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS |
                D3DCOMPILE_OPTIMIZATION_LEVEL3,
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
    Result = ::YukariD3DReflect(
        Code->GetBufferPointer(),
        Code->GetBufferSize(),
        Reflection.GetAddressOf());
    D3D11_SHADER_DESC Description = {};
    UINT Type = Vertex ? D3D11_SHVER_VERTEX_SHADER :
        Pixel ? D3D11_SHVER_PIXEL_SHADER : Geometry ?
        D3D11_SHVER_GEOMETRY_SHADER : D3D11_SHVER_COMPUTE_SHADER;
    if (FAILED(Result) || !Reflection ||
        FAILED(Reflection->GetDesc(&Description)) ||
        D3D11_SHVER_GET_TYPE(Description.Version) != Type ||
        D3D11_SHVER_GET_MAJOR(Description.Version) != 4 ||
        D3D11_SHVER_GET_MINOR(Description.Version) != 0)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    if ((Geometry || (!Vertex && Pipeline)) && Description.TempArrayCount)
    {
        auto Rows = Pipeline ? Pipeline->SharedRows : 0;
        ::TraceRegisters(Code.Get(), Target, Rows ? Rows : 1024);
    }
    if (!Pipeline)
    {
        Yukari::Trace("Graphics profile=%s verified bindings=%u",
            Target, Description.BoundResources);
        return VK_SUCCESS;
    }
    bool Output = false;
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
            auto View = Pipeline->Dimensions[Binding.BindPoint -
                Yukari::FirstTexture];
            auto Expected = View == VK_IMAGE_VIEW_TYPE_2D ?
                D3D_SRV_DIMENSION_TEXTURE2D : View == VK_IMAGE_VIEW_TYPE_3D ?
                D3D_SRV_DIMENSION_TEXTURE3D : View == VK_IMAGE_VIEW_TYPE_1D ?
                D3D_SRV_DIMENSION_TEXTURE1D : View == VK_IMAGE_VIEW_TYPE_CUBE ?
                D3D_SRV_DIMENSION_TEXTURECUBE : View ==
                VK_IMAGE_VIEW_TYPE_1D_ARRAY ? D3D_SRV_DIMENSION_TEXTURE1DARRAY :
                View == VK_IMAGE_VIEW_TYPE_2D_ARRAY ?
                D3D_SRV_DIMENSION_TEXTURE2DARRAY : D3D_SRV_DIMENSION_BUFFER;
            if (Pipeline->Multisampled &
                (1u << (Binding.BindPoint - Yukari::FirstTexture)))
            {
                Expected = View == VK_IMAGE_VIEW_TYPE_2D ?
                    D3D_SRV_DIMENSION_TEXTURE2DMS :
                    D3D_SRV_DIMENSION_TEXTURE2DMSARRAY;
            }
            if (View == VK_IMAGE_VIEW_TYPE_CUBE &&
                (Binding.ReturnType == D3D_RETURN_TYPE_SINT ||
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
            Serial ? 1u : Pipeline->LocalSizeX;
        auto Height = Pipeline->Workers || Serial ? 1u :
            Pipeline->LocalSizeY * Pipeline->LocalSizeZ;
        if (!Threads || Threads > Yukari::MaxInvocations || Z != 1 ||
            X != Width || Y != Height)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
    }
    return VK_SUCCESS;
}

VkResult Yukari::CompileShader(
    VkShaderStageFlagBits Stage,
    ComputeMode Mode,
    VkPipeline_T const& Pipeline,
    _In_reads_bytes_(Length) char const* Source,
    _In_ size_t Length,
    ComPtr<ID3DBlob>& Code)
{
    if (Mode == ComputeMode::Unavailable)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    return ::Compile(Stage, Stage == VK_SHADER_STAGE_COMPUTE_BIT &&
        Mode == ComputeMode::IndependentVertices, &Pipeline, Source,
        Length, Code);
}

VkResult Yukari::CompileGraphicsShader(
    VkShaderStageFlagBits Stage,
    _In_reads_bytes_(Length) char const* Source,
    _In_ size_t Length,
    ComPtr<ID3DBlob>& Code)
{
    return ::Compile(Stage, false, nullptr, Source, Length, Code);
}
