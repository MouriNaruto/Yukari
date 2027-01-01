/*
 * PROJECT:    Yukari
 * FILE:       ComputeStorage.h
 * PURPOSE:    SM4 scalar specialization and independent storage writes
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "Graphics.h"
#include <spirv_hlsl.hpp>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>

namespace Yukari
{
    inline bool ApplySpecialization(
        spirv_cross::CompilerHLSL& Compiler,
        VkSpecializationInfo const* Info,
        bool Record = true)
    {
        if (Info)
        {
            auto Constants = Compiler.get_specialization_constants();
            for (uint32_t N = 0; N < Info->mapEntryCount; ++N)
            {
                auto const& Entry = Info->pMapEntries[N];
                if (Entry.offset > Info->dataSize ||
                    Entry.size > Info->dataSize - Entry.offset)
                {
                    return false;
                }
                for (auto const& Key : Constants)
                {
                    if (Key.constant_id != Entry.constantID)
                    {
                        continue;
                    }
                    auto& Value = Compiler.get_constant(Key.id);
                    auto const& Type = Compiler.get_type(Value.constant_type);
                    bool Boolean = Type.basetype ==
                        spirv_cross::SPIRType::Boolean;
                    if (Entry.size != 4 || Type.vecsize != 1 ||
                        Type.columns != 1 || (!Boolean && Type.width != 32))
                    {
                        return false;
                    }
                    uint32_t Bits;
                    auto Bytes = static_cast<uint8_t const*>(Info->pData);
                    ::memcpy(&Bits, Bytes + Entry.offset, sizeof(Bits));
                    Value.m.c[0].r[0].u32 = Boolean ? (Bits ? 1u : 0u) : Bits;
                    if (Record)
                    {
                        Trace("Specialization id=%u bits=%u", Key.constant_id,
                            Bits);
                    }
                }
            }
        }
        return true;
    }

    inline bool SpecializeCompute(
        spirv_cross::CompilerHLSL& Compiler,
        VkSpecializationInfo const* Info,
        VkPipeline_T& Pipeline,
        bool Record = true)
    {
        if (!ApplySpecialization(Compiler, Info, Record))
        {
            return false;
        }
        // A LocalSizeId operand may be an OpSpecConstantOp, not a literal
        // constant. Resolve it once for both numthreads and the scheduler.
        // WorkgroupSize, when present, takes precedence over either mode.
        uint32_t Ids[3] = {};
        if (Compiler.get_execution_mode_bitset().get(
            spv::ExecutionModeLocalSizeId))
        {
            for (uint32_t Axis = 0; Axis < 3; ++Axis)
            {
                Ids[Axis] = Compiler.get_execution_mode_argument(
                    spv::ExecutionModeLocalSizeId,
                    Axis);
            }
            Compiler.unset_execution_mode(spv::ExecutionModeLocalSizeId);
        }
        spirv_cross::SpecializationConstant Local[3] = {};
        auto BuiltIn = Compiler.get_work_group_size_specialization_constants(
            Local[0], Local[1], Local[2]);
        if (!BuiltIn && Ids[0])
        {
            Compiler.set_execution_mode(
                spv::ExecutionModeLocalSize,
                Compiler.evaluate_constant_u32(Ids[0]),
                Compiler.evaluate_constant_u32(Ids[1]),
                Compiler.evaluate_constant_u32(Ids[2]));
        }
        uint32_t Size[3];
        for (uint32_t N = 0; N < 3; ++N)
        {
            Size[N] = Local[N].id ?
                Compiler.get_constant(Local[N].id).scalar() :
                Compiler.get_execution_mode_argument(
                    spv::ExecutionModeLocalSize, N);
        }
        Pipeline.LocalSizeX = Size[0];
        Pipeline.LocalSizeY = Size[1];
        Pipeline.LocalSizeZ = Size[2];
        return Size[0] && Size[1] && Size[2] && Size[2] <= 64 &&
            Size[0] <= Pipeline.InvocationLimit &&
            Size[1] <= Pipeline.InvocationLimit &&
            Size[0] * Size[1] * Size[2] <= Pipeline.InvocationLimit;
    }

    // Multiple SPIR-V constants can use one Vulkan specialization ID. The
    // bytes were applied to each type above. Cross needs unique macro names
    // or the first type's literal is numerically converted by the others.
    inline bool SeparateConstants(spirv_cross::CompilerHLSL& Compiler)
    {
        auto Constants = Compiler.get_specialization_constants();
        std::unordered_set<uint32_t> Reserved;
        for (auto const& Key : Constants)
        {
            Reserved.insert(Key.constant_id);
        }
        if (Reserved.size() == Constants.size())
        {
            return false;
        }
        std::unordered_set<uint32_t> Seen;
        uint32_t Next = 0;
        for (auto const& Key : Constants)
        {
            if (!Seen.insert(Key.constant_id).second)
            {
                while (Reserved.count(Next))
                {
                    ++Next;
                }
                Compiler.set_decoration(Key.id, spv::DecorationSpecId, Next++);
            }
        }
        Trace("SM4 specialization shared IDs remapped=%zu",
            Constants.size() - Reserved.size());
        return true;
    }

    // Keep ordinary scalar specializations in a pipeline-owned constant
    // buffer. The cache shares executable code, never these values. Reject
    // structural dependencies, including derived array or local sizes.
    inline void BindScalarConstants(
        spirv_cross::CompilerHLSL& Compiler,
        uint32_t const* Words,
        size_t Count,
        VkPipeline_T& Pipeline,
        std::string& Source)
    {
        // Independent masked stores only use OutputMask in c0. They can
        // share DXBC without sharing the specialization values in c7..c14.
        // Ordered programs reserve part of those rows for the scheduler.
        if (Pipeline.Ordered || Pipeline.CheckpointWords ||
            (Pipeline.BufferInfo && !Pipeline.MaskedStores) ||
            Source.find("YukariSpecBits") != std::string::npos ||
            Source.find("#ifndef SPIRV_CROSS_CONSTANT_ID_") ==
                std::string::npos)
        {
            return;
        }
        std::vector<uint8_t> Literal(Words[3]);
        for (size_t N = 5; N < Count;)
        {
            auto Code = Words + N;
            auto Length = Code[0] >> 16;
            auto Op = static_cast<spv::Op>(Code[0] & 0xffff);
            if (!Length || Length > Count - N ||
                Op == spv::OpExecutionModeId ||
                (Op == spv::OpSpecConstantOp && (Length != 6 ||
                    (Code[3] != spv::OpIEqual &&
                        Code[3] != spv::OpINotEqual &&
                        Code[3] != spv::OpIAdd && Code[3] != spv::OpISub &&
                        Code[3] != spv::OpIMul))) ||
                (Op == spv::OpTypeArray && (Length != 4 ||
                    Code[3] >= Literal.size() || !Literal[Code[3]])))
            {
                return;
            }
            if (Op == spv::OpSpecConstantComposite)
            {
                // Floating vectors cannot encode WorkgroupSize. Cross
                // constructs them from the original scalar expressions.
                auto const& Type = Compiler.get_type(Code[1]);
                if (Type.basetype != spirv_cross::SPIRType::Float ||
                    Type.width != 32 || Type.columns != 1 ||
                    !Type.array.empty() || Type.vecsize < 2 ||
                    Type.vecsize > 4 || Length != 3u + Type.vecsize)
                {
                    return;
                }
            }
            if (Op == spv::OpConstant && Length == 4 &&
                Code[2] < Literal.size())
            {
                Literal[Code[2]] = 1;
            }
            N += Length;
        }
        auto Constants = Compiler.get_specialization_constants();
        auto& Data = Pipeline.Scalars.Words;
        bool Seen[ARRAYSIZE(Data)] = {};
        for (auto const& Key : Constants)
        {
            if (Key.constant_id < ARRAYSIZE(Data))
            {
                if (Seen[Key.constant_id])
                {
                    return;
                }
                Seen[Key.constant_id] = true;
            }
        }
        uint32_t Bound = 0;
        for (auto const& Key : Constants)
        {
            uint32_t Id = Key.constant_id;
            if (Id >= ARRAYSIZE(Data))
            {
                continue;
            }
            auto const& Value = Compiler.get_constant(Key.id);
            auto const& Type = Compiler.get_type(Value.constant_type);
            using Scalar = spirv_cross::SPIRType;
            if (Type.width != 32 || Type.vecsize != 1 || Type.columns != 1 ||
                !Type.array.empty() || (Type.basetype != Scalar::Int &&
                    Type.basetype != Scalar::UInt &&
                    Type.basetype != Scalar::Float))
            {
                continue;
            }
            auto Macro = "SPIRV_CROSS_CONSTANT_ID_" + std::to_string(Id);
            auto Define = "#ifndef " + Macro + "\n#define " + Macro + " ";
            auto Start = Source.find(Define);
            if (Start == std::string::npos)
            {
                continue;
            }
            Start += Define.size();
            auto End = Source.find('\n', Start);
            if (End == std::string::npos ||
                Source.compare(End, 8, "\n#endif\n"))
            {
                continue;
            }
            auto Bits = "YukariSpecBits[" + std::to_string(Id / 4) + "]." +
                "xyzw"[Id % 4];
            if (Type.basetype != Scalar::UInt)
            {
                Bits = (Type.basetype == Scalar::Int ? "asint(" : "asfloat(") +
                    Bits + ")";
            }
            Source.replace(Start, End - Start, Bits);
            Data[Id] = Value.scalar();
            ++Bound;
        }
        if (Bound)
        {
            Pipeline.BufferInfo = true;
            Trace("SM4 scalar constants bound=%u", Bound);
        }
    }

    // A float specialization can also be converted to a signed word in a
    // different storage path. OpConvertFToS has no defined result outside
    // the representable range. Choose saturation there (FXC X4114), but
    // retain the original bits at every float use, even in the same shader.
    inline void LowerIntegerCasts(
        spirv_cross::CompilerHLSL& Compiler,
        std::string& Source)
    {
        for (auto const& Key : Compiler.get_specialization_constants())
        {
            auto const& Value = Compiler.get_constant(Key.id);
            auto const& Type = Compiler.get_type(Value.constant_type);
            if (Type.basetype != spirv_cross::SPIRType::Float ||
                Type.width != 32 || Type.vecsize != 1 || Type.columns != 1)
            {
                continue;
            }
            auto Bits = Value.scalar();
            auto Magnitude = Bits & 0x7fffffffu;
            if (Magnitude < 0x4f000000u || Bits == 0xcf000000u ||
                Magnitude > 0x7f800000u || Compiler.get_name(Key.id).empty())
            {
                continue;
            }
            auto Cast = "int(" + Compiler.get_name(Key.id) + ")";
            size_t Start = 0;
            while ((Start = Source.find(Cast, Start)) != std::string::npos)
            {
                if (Start && ::strchr("_0123456789abcdefghijklmnopqrstuvwxyz"
                    "ABCDEFGHIJKLMNOPQRSTUVWXYZ", Source[Start - 1]))
                {
                    Start += Cast.size();
                    continue;
                }
                Source.replace(Start, Cast.size(), (Bits >> 31) ?
                    "(-2147483647 - 1)" : "2147483647");
                Trace("SM4 float to signed overflow id=%u", Key.constant_id);
            }
        }
    }

    // Fold scalar integer specialization comparisons before FXC builds its
    // control-flow graph. Cross emits an if/else per conditional load, even
    // for identical specialization conditions repeated hundreds of times.
    inline void NameComparisons(
        spirv_cross::CompilerHLSL& Compiler,
        uint32_t const* Words,
        size_t Count,
        std::vector<uint8_t>& Comparisons)
    {
        Comparisons.resize(Words[3]);
        std::vector<uint8_t> Scalar(Words[3]);
        for (size_t Offset = 5; Offset < Count;)
        {
            auto Code = Words + Offset;
            uint32_t Length = Code[0] >> 16;
            auto Op = static_cast<spv::Op>(Code[0] & 0xffff);
            Offset += Length;
            if (Length == 4 && (Op == spv::OpConstant ||
                Op == spv::OpSpecConstant) && Code[2] < Scalar.size())
            {
                Scalar[Code[2]] = 1;
            }
            if (Length != 6 || Op != spv::OpSpecConstantOp ||
                (Code[3] != spv::OpIEqual && Code[3] != spv::OpINotEqual) ||
                Code[4] >= Scalar.size() || !Scalar[Code[4]] ||
                Code[5] >= Scalar.size() || !Scalar[Code[5]])
            {
                continue;
            }
            auto const& A = Compiler.get_constant(Code[4]);
            auto const& B = Compiler.get_constant(Code[5]);
            if (Compiler.get_type(A.constant_type).width == 32)
            {
                bool Equal = A.scalar() == B.scalar();
                bool Value = Equal == (Code[3] == spv::OpIEqual);
                // Keep the identifier stable when both arms remain in the
                // shader. Any actual fold is part of the full source key.
                Comparisons.at(Code[2]) = Value ? 2 : 1;
                Compiler.set_name(Code[2], "YukariCompare" +
                    std::to_string(Code[2]));
            }
        }
    }

    inline void FoldComparisons(
        std::string& Source,
        std::vector<uint8_t> const& Comparisons)
    {
        constexpr char Test[] = "if (YukariCompare";
        size_t Start = 0;
        while ((Start = Source.find(Test, Start)) != std::string::npos)
        {
            auto Begin = Start;
            Start += sizeof(Test) - 1;
            char* Stop = nullptr;
            auto Id = ::strtoul(Source.data() + Start, &Stop, 10);
            if (*Stop != ')' || Id >= Comparisons.size() || !Comparisons[Id])
            {
                continue;
            }
            bool Value = Comparisons[Id] == 2;
            size_t End = Stop - Source.data();
            auto Next = [&](size_t N)
            {
                return Source.find_first_not_of(" \r\n\t", N);
            };
            size_t Left = Next(End + 1);
            if (Left >= Source.size() || Source[Left] != '{')
            {
                continue;
            }
            size_t Middle = Source.find_first_of("{}", Left + 1);
            if (Middle >= Source.size() || Source[Middle] != '}')
            {
                continue;
            }
            size_t Else = Next(Middle + 1);
            if (Else >= Source.size() || Source.compare(Else, 4, "else"))
            {
                continue;
            }
            size_t Right = Next(Else + 4);
            if (Right >= Source.size() || Source[Right] != '{')
            {
                continue;
            }
            End = Source.find_first_of("{}", Right + 1);
            if (End >= Source.size() || Source[End] != '}')
            {
                continue;
            }
            auto Chosen = Value ? Source.substr(Left, Middle - Left + 1) :
                Source.substr(Right, End - Right + 1);
            Source.replace(Begin, End - Begin + 1, Chosen);
            Start = Begin + Chosen.size();
        }
    }

    // Avoid expanding f32tof16 at every narrow arithmetic boundary in a
    // shared tile. Round the discarded bits to nearest, ties to even. For
    // subnormals the scaled FP32 mantissa is exact, including the carry
    // from the largest subnormal to the smallest normal.
    constexpr char HalfPackBody[] = R"(uint2 Bits = asuint(value);
    uint2 M = Bits & 0x7fffffffu;
    uint2 Normal = ((M + 4095u + ((M >> 13u) & 1u)) >> 13u) - 0x1c000u;
    float2 Small = asfloat(min(M, 0x38800000u)) * 16777216.0f;
    uint2 Half = M < 0x38800000u ? uint2(round(Small)) : Normal;
    uint2 Special = M > 0x7f800000u ? 0x7e00u | (M >> 13u & 511u) : 0x7c00u;
    uint2 Packed = ((Bits >> 16u) & 0x8000u) |
        (M >= 0x477ff000u ? Special : Half);)";

    inline bool LowerHalfPack(std::string& Source)
    {
        constexpr char Original[] = "uint2 Packed = f32tof16(value);";
        auto Start = Source.find(Original);
        if (Start == std::string::npos)
        {
            return false;
        }
        Source.replace(Start, sizeof(Original) - 1, HalfPackBody);
        Trace("SM4 binary16 nearest even pack");
        return true;
    }

    // FXC expands each SM4 f16tof32 into a mantissa normalization search.
    // Binary16 subnormals are exact multiples of 2^-24, normal in binary32.
    // Rebase the other exponents, preserving signed zero and NaN payloads.
    constexpr char HalfUnpackBody[] = R"({
    uint2 Bits = uint2(value & 0xffffu, value >> 16u);
    uint2 Magnitude = Bits & 0x7fffu;
    uint2 Normal = (Magnitude << 13u) +
        (Magnitude >= 0x7c00u ? 0x70000000u : 0x38000000u);
    uint2 Small = asuint(float2(Magnitude) * (1.0f / 16777216.0f));
    uint2 Result = Magnitude < 0x0400u ? Small : Normal;
    return asfloat(Result | ((Bits & 0x8000u) << 16u));
})";

    inline void LowerHalfUnpack(std::string& Source)
    {
        constexpr char Original[] = R"(float2 spvUnpackHalf2x16(uint value)
{
    return f16tof32(uint2(value & 0xffff, value >> 16));
})";
        auto Start = Source.find(Original);
        if (Start == std::string::npos)
        {
            return;
        }
        Source.replace(Start, sizeof(Original) - 1,
            std::string("float2 spvUnpackHalf2x16(uint value)\n") +
                HalfUnpackBody);
        Trace("SM4 binary16 unpack lowered");
    }

    // Convert a typed 32-bit texel write to the byte-addressed output.
    // Image coordinates and UNORM conversion are evaluated on the GPU.
    inline bool LowerStorageImage(
        std::string& Source,
        VkPipeline_T const& Pipeline)
    {
        std::string Name = "YukariOutput";
        std::string Declaration = Pipeline.TexelOutput ? "RWBuffer<float> " :
            Pipeline.RowOutput ? "RWTexture1D<float> " :
            Pipeline.VolumeOutput ? "RWTexture3D<float> " :
            Pipeline.PackedColorOutput ? "RWTexture2D<unorm float4> " :
            "RWTexture2D<float> ";
        Declaration += Name + " : register(u0);";
        size_t Start = Source.find(Declaration);
        if (Start == std::string::npos)
        {
            return false;
        }
        Source.erase(Start, Declaration.size());
        Start = Source.find(Name + "[");
        if (Start == std::string::npos)
        {
            return false;
        }
        auto Left = Start + Name.size() + 1;
        auto Right = Source.find("] = ", Left);
        auto End = Source.find(';', Left);
        if (Right == std::string::npos || End == std::string::npos ||
            End <= Right + 4 || Source.find(Name, Left) != std::string::npos)
        {
            return false;
        }
        auto Coord = Source.substr(Left, Right - Left);
        auto Value = Source.substr(Right + 4, End - Right - 4);
        if (Pipeline.TexelOutput || Pipeline.RowOutput)
        {
            Coord = "int3(" + Coord + ", 0, 0)";
        }
        else if (!Pipeline.VolumeOutput)
        {
            Coord = "int3(" + Coord + ", 0)";
        }
        auto Convert = Pipeline.PackedColorOutput ? "YukariPackColor" :
            "asuint";
        Source.replace(Start, End - Start, Name + ".Store(YukariAddress(" +
            Coord + "), " + Convert + "(" + Value + "))");
        if (Pipeline.PackedColorOutput)
        {
            Source.insert(0, R"(
uint YukariPackColor(float4 value)
{
    uint4 bytes = uint4(round(saturate(value) * 255.0f));
    return bytes.x | (bytes.y << 8u) | (bytes.z << 16u) | (bytes.w << 24u);
}
)");
        }
        Source.insert(0, R"(
RWByteAddressBuffer YukariOutput : register(u0);
uint YukariAddress(int3 p)
{
    uint3 c = uint3(p);
    if (any(c >= YukariExtent.xyz)) return 0xfffffffcu;
    return (c.x + YukariExtent.x * (c.y + YukariExtent.y * c.z)) * 4u;
}
)");
        return true;
    }

    // A point can route a single output word to any texel. Require a single
    // terminal scalar store, not a conditional store in a loop or a load.
    inline bool LowerPointStore(std::string& Source)
    {
        std::string Declaration =
            "RWByteAddressBuffer YukariOutput : register(u0);";
        auto Start = Source.find(Declaration);
        if (Start == std::string::npos)
        {
            return false;
        }
        std::string Store = "YukariOutput.Store(";
        auto Position = Source.find("YukariOutput", Start + Declaration.size());
        auto Body = Source.find("void comp_main()\n{");
        auto End = Source.find(";\n}", Position);
        if (Position == std::string::npos || Body == std::string::npos ||
            Position <= Body ||
            Source.compare(Position, Store.size(), Store) ||
            Source.find("YukariOutput", Position + Store.size()) !=
                std::string::npos || End == std::string::npos ||
            Source.find(';', Position) != End ||
            Source.find("\n}", Body) != End + 1)
        {
            return false;
        }
        Source.replace(Position, Store.size(), "YukariWrite(");
        Source.erase(Start, Declaration.size());
        Source.insert(0, R"(
static uint YukariByte = 0xffffffffu;
static uint YukariWord = 0u;
void YukariWrite(uint address, uint value)
{
    YukariByte = address;
    YukariWord = value;
}
)");
        return true;
    }
}
