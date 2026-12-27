/*
 * PROJECT:    Yukari
 * FILE:       IntegerDivision.h
 * PURPOSE:    Arithmetic lowering for strict Shader Model 4 compilation
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include <spirv.hpp>
#include <GLSL.std.450.h>
#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Yukari
{
    // Unoptimized frontends may evaluate the two smoothstep edges with
    // consecutive loads, optionally splatting each one. Only match plain
    // loads from the same function variable, with no intervening writes.
    struct SmoothEdges
    {
        std::unordered_set<uint32_t> Locals;
        uint32_t Pointer = 0;
        uint32_t Previous = 0;
        uint32_t Value = 0;

        void Observe(spv::Op Op, uint32_t const* Code, uint32_t Length)
        {
            if (Op == spv::OpVariable && Length >= 4 &&
                Code[3] == spv::StorageClassFunction)
            {
                this->Locals.insert(Code[2]);
            }
            if (Op == spv::OpLoad && Length == 4)
            {
                this->Previous = this->Pointer == Code[3] ? this->Value : 0;
                this->Pointer = Code[3];
                this->Value = Code[2];
            }
            else if (Op == spv::OpCompositeConstruct && Length >= 5 &&
                Length <= 7 && this->Value &&
                std::all_of(Code + 3, Code + Length, [this](uint32_t Id)
                {
                    return Id == this->Value;
                }))
            {
                this->Value = Code[2];
            }
            else
            {
                this->Value = this->Previous = 0;
            }
        }

        bool Equal(uint32_t Left, uint32_t Right) const
        {
            return Left == Right || (this->Previous == Left &&
                this->Value == Right && this->Locals.count(this->Pointer));
        }
    };

    // Repeated additions of the same SSA value are a multiply and an add
    // modulo 2^32. Leave the last addition intact: only the intermediates
    // proven to have no other uses or decorations can be reassociated.
    inline size_t FoldUnsignedAdds(
        uint32_t const* Words,
        size_t Count,
        size_t Start,
        std::vector<uint8_t>& Occurrences,
        std::vector<uint32_t>& Constants,
        std::vector<uint32_t>& Output)
    {
        constexpr uint32_t Width = 5;
        constexpr uint32_t Add = (Width << 16) | spv::OpIAdd;
        auto First = Words + Start;
        auto Second = First + Width;
        if (Count - Start < 4 * Width ||
            Second[0] != Add ||
            First[2 * Width] != Add ||
            First[3 * Width] != Add)
        {
            return 0;
        }
        auto Step = Second[3] == First[2] ? Second[4] : Second[3];
        if (Step != First[3] && Step != First[4])
        {
            return 0;
        }
        if (Occurrences.empty())
        {
            // Counting literals as possible references can only shorten a
            // chain. Saturate after the definition and one use.
            Occurrences.resize(Words[3]);
            for (size_t I = 5; I < Count; ++I)
            {
                auto Id = Words[I];
                if (Id < Occurrences.size() && Occurrences[Id] < 3)
                {
                    ++Occurrences[Id];
                }
            }
        }
        size_t Offset = Start;
        uint32_t Sum = 0;
        while (Count - Offset >= 2 * Width)
        {
            auto Current = Words + Offset;
            auto Next = Current + Width;
            auto Id = Current[2];
            if (!Id ||
                Id >= Occurrences.size() ||
                Occurrences[Id] != 2 ||
                Next[0] != Add ||
                Next[1] != First[1] ||
                !((Next[3] == Id && Next[4] == Step) ||
                    (Next[3] == Step && Next[4] == Id)))
            {
                break;
            }
            Sum = Id;
            Offset += Width;
        }
        auto Terms = static_cast<uint32_t>((Offset - Start) / Width);
        if (Terms < 3)
        {
            return 0;
        }

        // Reuse two private result IDs without increasing the module bound.
        auto Type = First[1];
        auto Factor = First[2];
        auto Product = Second[2];
        auto Base = First[3] == Step ? First[4] : First[3];
        Constants.insert(Constants.end(), {
            (4u << 16) | spv::OpConstant, Type, Factor, Terms });
        Output.insert(Output.end(), {
            (5u << 16) | spv::OpIMul, Type, Product, Step, Factor,
            Add, Type, Sum, Base, Product });
        Trace("Unsigned additions folded=%u", Terms);
        return Offset - Start;
    }

    // FXC emits X3556 for signed integer division and modulus. Keep /WX and
    // use unsigned magnitudes, including for INT_MIN. Restore the sign of
    // the quotient (SDiv), dividend (SRem), or divisor (SMod) as specified.
    inline std::vector<uint32_t> LowerArithmetic(
        uint32_t const* Words,
        size_t Count)
    {
        if (Count < 5 || !Words[3] || Words[3] > 0x3fffff)
        {
            return {};
        }
        uint32_t Standard = 0;
        SmoothEdges Edges;
        std::vector<uint8_t> Occurrences;
        std::vector<uint32_t> Factors;
        // Narrowing preserves the original type IDs when widening SSA
        // registers. Match the actual operand type, not the last signed
        // declaration: both int and a widened short can now have width 32.
        struct Shape
        {
            uint32_t Scalar;
            uint32_t Count;
        };
        std::unordered_map<uint32_t, Shape> Integers;
        std::unordered_map<uint32_t, uint32_t> UnsignedVectors;
        std::unordered_map<uint32_t, uint32_t> VectorTypes;
        std::unordered_map<uint32_t, uint32_t> Pairs;
        std::unordered_set<uint32_t> RuntimeArrays;
        uint32_t SignedWord = 0;
        std::unordered_map<uint32_t, uint32_t> Zeros;
        uint32_t Unsigned = 0;
        uint32_t Boolean = 0;
        uint32_t Float = 0;
        uint32_t FloatZero[2] = {};
        uint32_t FloatTypes[5] = {};
        uint32_t Bounds[4] = {};
        uint32_t HalfLimits[6] = {};
        uint32_t Infinity[2] = {};
        std::unordered_set<uint32_t> Shared;
        std::unordered_set<uint32_t> Divisors;
        std::unordered_set<uint32_t> Precise;
        std::unordered_map<uint32_t, uint32_t> Undefined;
        std::unordered_set<uint32_t> DeviceIndices;
        uint32_t DivisorZero = 0;
        uint32_t DivisorOne = 0;
        uint32_t Unit = 0;
        uint32_t Absolute = 0;
        uint32_t Exponent = 0;
        uint32_t UnsignedZero = 0;
        size_t Functions = 0;
        uint32_t Next = Words[3];
        std::vector<uint32_t> Output(Words, Words + 5);
        for (size_t Offset = 5; Offset < Count;)
        {
            auto Code = Words + Offset;
            uint32_t Length = Code[0] >> 16;
            auto Op = static_cast<spv::Op>(Code[0] & 0xffff);
            if (!Length || Length > Count - Offset)
            {
                return {};
            }
            Offset += Length;
            bool EmptyStep = Op == spv::OpExtInst && Length == 8 &&
                Standard && Code[3] == Standard &&
                Code[4] == GLSLstd450SmoothStep &&
                Edges.Equal(Code[5], Code[6]);
            Edges.Observe(Op, Code, Length);
            if (Functions &&
                Op == spv::OpIAdd &&
                Length == 5 &&
                Unsigned &&
                Code[1] == Unsigned)
            {
                auto Folded = FoldUnsignedAdds(
                    Words,
                    Count,
                    Offset - Length,
                    Occurrences,
                    Factors,
                    Output);
                if (Folded)
                {
                    Offset += Folded - Length;
                    continue;
                }
            }
            if (Op == spv::OpExtInstImport && Length == 6 &&
                !::memcmp(Code + 2, "GLSL.std.450", sizeof("GLSL.std.450")))
            {
                Standard = Code[1];
            }
            // GLSL.std.450 Pow is undefined for negative bases. FAbs is
            // identity on its defined domain and makes that domain explicit
            // to FXC (X3571), without a shader-specific warning exemption.
            if (Op == spv::OpExtInst && Length == 7 && Standard &&
                Code[3] == Standard && Code[4] == GLSLstd450Pow)
            {
                if (Next == 0x3fffff)
                {
                    return {};
                }
                uint32_t Base = Next++;
                Output.insert(Output.end(), {
                    (6u << 16) | spv::OpExtInst, Code[1], Base,
                    Standard, GLSLstd450FAbs, Code[5],
                    Code[0], Code[1], Code[2], Standard, Code[4],
                    Base, Code[6] });
                Trace("SM4 GLSL.std.450 Pow domain lowered");
                continue;
            }
            if (Op == spv::OpTypeFloat && Length == 3 && Code[2] == 32)
            {
                Float = FloatTypes[1] = Code[1];
            }
            if (Op == spv::OpTypeVector && Length == 4 && Float &&
                Code[2] == Float && Code[3] >= 2 && Code[3] <= 4)
            {
                FloatTypes[Code[3]] = Code[1];
            }
            if (Op == spv::OpConstant && Length == 4 && Code[1] == Float &&
                !(Code[3] & 0x7fffffffu))
            {
                FloatZero[Code[3] >> 31] = Code[2];
            }
            if (Op == spv::OpFunction && !Functions)
            {
                Functions = Output.size();
            }
            // FXC rejects literal FP32 division by zero even in a discarded
            // vector component. Multiply by the signed reciprocal instead;
            // 0 * infinity produces a NaN, not a finite substitute.
            if (Op == spv::OpFDiv && Length == 5 && Float &&
                Code[1] == Float && Code[4] && Functions &&
                (Code[4] == FloatZero[0] || Code[4] == FloatZero[1]))
            {
                uint32_t Sign = Code[4] == FloatZero[1];
                if (!Infinity[Sign])
                {
                    if (Next == 0x3fffff)
                    {
                        return {};
                    }
                    Infinity[Sign] = Next++;
                    Output.insert(Output.begin() + Functions, {
                        (4u << 16) | spv::OpConstant, Float, Infinity[Sign],
                        0x7f800000u | (Sign << 31) });
                }
                Output.insert(Output.end(), { (5u << 16) | spv::OpFMul,
                    Float, Code[2], Code[3], Infinity[Sign] });
                Trace("SM4 signed infinite reciprocal");
                continue;
            }
            if (Op == spv::OpTypeInt && Length == 4 && Code[2] == 32)
            {
                if (Code[3])
                {
                    SignedWord = Code[1];
                    Integers[Code[1]] = { Code[1], 1 };
                }
                else
                {
                    Unsigned = Code[1];
                }
            }
            if (Op == spv::OpTypeVector && Length == 4 &&
                Integers.count(Code[2]) && Code[3] >= 2 && Code[3] <= 4)
            {
                Integers[Code[1]] = { Code[2], Code[3] };
            }
            if (Op == spv::OpTypeVector && Length == 4 && Unsigned &&
                Code[2] == Unsigned && Code[3] >= 2 && Code[3] <= 4)
            {
                UnsignedVectors[Code[1]] = Code[3];
            }
            if (Length >= 3 && (UnsignedVectors.count(Code[1]) ||
                (Integers.count(Code[1]) && Integers.at(Code[1]).Count > 1)))
            {
                bool Result;
                bool Typed;
                spv::HasResultAndType(Op, &Result, &Typed);
                if (Typed)
                {
                    VectorTypes[Code[2]] = Code[1];
                }
            }
            if (Op == spv::OpTypeBool && Length == 2)
            {
                Boolean = Code[1];
            }
            if (Op == spv::OpFunction && !Integers.empty() &&
                (!Boolean || !Unsigned))
            {
                if (Next > 0x3fffff - 3)
                {
                    return {};
                }
                if (!Boolean)
                {
                    Boolean = Next++;
                    Output.insert(Output.end(), {
                        (2u << 16) | spv::OpTypeBool, Boolean });
                }
                if (!Unsigned)
                {
                    Unsigned = Next++;
                    Output.insert(Output.end(), {
                        (4u << 16) | spv::OpTypeInt, Unsigned, 32, 0 });
                }
                Functions = Output.size();
            }
            auto Emit = [&](spv::Op Operation, uint32_t Type,
                std::initializer_list<uint32_t> Arguments)
            {
                uint32_t Id = Next++;
                uint32_t Size = static_cast<uint32_t>(Arguments.size()) + 3;
                Output.insert(Output.end(), {
                    (Size << 16) | Operation, Type, Id });
                Output.insert(Output.end(), Arguments);
                return Id;
            };
            // An unused unsized value cannot be initialized as an HLSL
            // constant. The runtime array type itself may still back an SSBO.
            if (Op == spv::OpTypeRuntimeArray && Length == 3)
            {
                RuntimeArrays.insert(Code[1]);
            }
            if (Op == spv::OpUndef && Length == 3 &&
                RuntimeArrays.count(Code[1]) && (!Functions ||
                    std::find(Output.begin() + Functions, Output.end(),
                        Code[2]) == Output.end()) &&
                std::find(Words + Offset, Words + Count, Code[2]) ==
                    Words + Count)
            {
                continue;
            }
            // HLSL out arguments cannot point into a byte-address resource.
            // Materialize the pair once and store its second member through
            // the original SPIR-V pointer, retaining its layout and guards.
            if (Functions && Standard && Op == spv::OpExtInst && Length == 7 &&
                Code[3] == Standard && Code[4] == GLSLstd450Modf)
            {
                if (Next > 0x3fffff - 3)
                {
                    return {};
                }
                auto& Pair = Pairs[Code[1]];
                if (!Pair)
                {
                    Pair = Next++;
                    Output.insert(Output.begin() + Functions, {
                        (4u << 16) | spv::OpTypeStruct, Pair,
                        Code[1], Code[1] });
                    Functions += 4;
                }
                auto Split = Emit(spv::OpExtInst, Pair,
                    { Standard, GLSLstd450ModfStruct, Code[5] });
                auto Whole = Emit(spv::OpCompositeExtract, Code[1],
                    { Split, 1 });
                Output.insert(Output.end(), {
                    (5u << 16) | spv::OpCompositeExtract, Code[1], Code[2],
                    Split, 0, (3u << 16) | spv::OpStore, Code[6], Whole });
                continue;
            }
            // The only device group contains one physical device and the
            // only valid command mask is bit zero. DeviceIndex is the
            // group-local index, not the DXGI adapter ordinal.
            if (Op == spv::OpDecorate && Length == 4 &&
                Code[2] == spv::DecorationBuiltIn &&
                Code[3] == spv::BuiltInDeviceIndex)
            {
                DeviceIndices.insert(Code[1]);
            }
            if (Functions && Op == spv::OpLoad && Length == 4 &&
                !DeviceIndices.empty() && DeviceIndices.count(Code[3]))
            {
                if (Code[1] != Unsigned && (!Integers.count(Code[1]) ||
                    Integers.at(Code[1]).Count != 1))
                {
                    return {};
                }
                Output.insert(Output.begin() + Functions, {
                    (3u << 16) | spv::OpConstantNull, Code[1], Code[2] });
                Functions += 3;
                Trace("Single-device group shader index=0");
                continue;
            }
            // Integer equality compares bits. Cross emits per-component
            // comparisons without normalizing signedness for vector operands
            // (notably a signed vector converted to bool against uint zero).
            if (Functions && Length == 5 &&
                (Op == spv::OpIEqual || Op == spv::OpINotEqual) &&
                VectorTypes.count(Code[3]) && VectorTypes.count(Code[4]) &&
                VectorTypes.at(Code[3]) != VectorTypes.at(Code[4]))
            {
                if (Next >= 0x3fffff)
                {
                    return {};
                }
                auto Right = Emit(spv::OpBitcast, VectorTypes.at(Code[3]),
                    { Code[4] });
                Output.insert(Output.end(), { Code[0], Code[1], Code[2],
                    Code[3], Right });
                continue;
            }
            // HLSL warns on unary minus of an unsigned word. Unsigned
            // subtraction has exactly the required modulo-2^32 behavior.
            if (Functions && Op == spv::OpSNegate && Length == 4 &&
                (Code[1] == Unsigned || UnsignedVectors.count(Code[1])))
            {
                auto& Zero = Zeros[Code[1]];
                if (!Zero)
                {
                    if (Next >= 0x3fffff)
                    {
                        return {};
                    }
                    Zero = Next++;
                    Output.insert(Output.begin() + Functions, {
                        (3u << 16) | spv::OpConstantNull, Code[1], Zero });
                    Functions += 3;
                }
                Output.insert(Output.end(), { (5u << 16) | spv::OpISub,
                    Code[1], Code[2], Zero, Code[3] });
                continue;
            }
            // Neither modulo by zero nor smoothstep with identical edges
            // has a defined GLSL result. Materialize a typed zero only for
            // these proven cases, before FXC diagnoses a zero divisor.
            bool ZeroMod = Op == spv::OpFMod && Length == 5 && Float &&
                Code[1] == Float && Code[4] &&
                (Code[4] == FloatZero[0] || Code[4] == FloatZero[1]);
            if (Functions && (EmptyStep || ZeroMod))
            {
                Output.insert(Output.begin() + Functions, {
                    (3u << 16) | spv::OpConstantNull, Code[1], Code[2] });
                Functions += 3;
                continue;
            }
            // Cross omits returns of OpUndef. Materialize an allowed value
            // for a scalar or vector numeric return rather than falling
            // off the end of a non-void HLSL function (X3507).
            if (Op == spv::OpUndef && Length == 3 && Code[1] &&
                (Integers.count(Code[1]) || Code[1] == Unsigned ||
                    std::find(FloatTypes + 1, FloatTypes + 5, Code[1]) !=
                        FloatTypes + 5))
            {
                Undefined[Code[2]] = Code[1];
            }
            if (Op == spv::OpReturnValue && Length == 2 && Functions &&
                Undefined.count(Code[1]))
            {
                if (Next >= 0x3fffff)
                {
                    return {};
                }
                auto Value = Next++;
                Output.insert(Output.begin() + Functions, {
                    (3u << 16) | spv::OpConstantNull,
                    Undefined.at(Code[1]), Value });
                Functions += 3;
                Output.insert(Output.end(), { Code[0], Value });
                continue;
            }
            // Quantize, unlike PackHalf2x16, must flush values below the
            // smallest binary16 normal and overflow to signed infinity.
            // Drop the low 13 fraction bits (round toward zero) only in
            // range. Integer comparisons also preserve NaNs under FXC /O3.
            if (Op == spv::OpQuantizeToF16 && Length == 4 && Functions)
            {
                uint32_t Width = 1;
                while (Width <= 4 && FloatTypes[Width] != Code[1])
                {
                    ++Width;
                }
                if (!Float || Width > 4 || Next > 0x3fffff - 64)
                {
                    return {};
                }
                if (!HalfLimits[0])
                {
                    std::vector<uint32_t> Globals;
                    if (!Unsigned)
                    {
                        Unsigned = Next++;
                        Globals.insert(Globals.end(), {
                            (4u << 16) | spv::OpTypeInt, Unsigned, 32, 0 });
                    }
                    if (!Boolean)
                    {
                        Boolean = Next++;
                        Globals.insert(Globals.end(), {
                            (2u << 16) | spv::OpTypeBool, Boolean });
                    }
                    uint32_t Bits[] = { 0x7fffffffu, 0x80000000u,
                        0x38800000u, 0x477fe000u, 0x7f800000u, 0xffffe000u };
                    for (uint32_t I = 0; I < 6; ++I)
                    {
                        HalfLimits[I] = Next++;
                        Globals.insert(Globals.end(), {
                            (4u << 16) | spv::OpConstant, Unsigned,
                            HalfLimits[I], Bits[I] });
                    }
                    Output.insert(Output.begin() + Functions, Globals.begin(),
                        Globals.end());
                    Functions += Globals.size();
                }
                uint32_t Components[4] = {};
                for (uint32_t K = 0; K < Width; ++K)
                {
                    auto Value = Width == 1 ? Code[3] : Emit(
                        spv::OpCompositeExtract, Float, { Code[3], K });
                    auto Bits = Emit(spv::OpBitcast, Unsigned, { Value });
                    auto Magnitude = Emit(spv::OpBitwiseAnd, Unsigned,
                        { Bits, HalfLimits[0] });
                    auto Sign = Emit(spv::OpBitwiseAnd, Unsigned,
                        { Bits, HalfLimits[1] });
                    auto Small = Emit(spv::OpULessThan, Boolean,
                        { Magnitude, HalfLimits[2] });
                    auto Large = Emit(spv::OpUGreaterThan, Boolean,
                        { Magnitude, HalfLimits[3] });
                    auto NaN = Emit(spv::OpUGreaterThan, Boolean,
                        { Magnitude, HalfLimits[4] });
                    auto Inf = Emit(spv::OpBitwiseOr, Unsigned,
                        { Sign, HalfLimits[4] });
                    auto Normal = Emit(spv::OpBitwiseAnd, Unsigned,
                        { Bits, HalfLimits[5] });
                    auto Result = Emit(spv::OpSelect, Unsigned,
                        { Small, Sign, Normal });
                    Result = Emit(spv::OpSelect, Unsigned,
                        { Large, Inf, Result });
                    Result = Emit(spv::OpSelect, Unsigned,
                        { NaN, Bits, Result });
                    Components[K] = Emit(spv::OpBitcast, Float, { Result });
                }
                auto Make = Width == 1 ? spv::OpCopyObject :
                    spv::OpCompositeConstruct;
                Output.insert(Output.end(), {
                    ((3u + Width) << 16) | Make, Code[1], Code[2] });
                Output.insert(Output.end(), Components, Components + Width);
                continue;
            }
            // FXC's exponential expansion of tanh can overflow to inf/inf.
            // For |x| >= 10 the distance to +/-1 is below half an FP32
            // ulp. Bound the intrinsic itself and select the exact limit.
            // Ordered comparisons leave NaNs on the original path.
            if (Op == spv::OpExtInst && Length == 6 && Standard &&
                Code[3] == Standard && Code[4] == GLSLstd450Tanh &&
                Float && Functions)
            {
                uint32_t Width = 1;
                while (Width <= 4 && FloatTypes[Width] != Code[1])
                {
                    ++Width;
                }
                if (Width > 4 || Next > 0x3fffff - 40)
                {
                    return {};
                }
                if (!Boolean)
                {
                    Boolean = Next++;
                    Output.insert(Output.begin() + Functions, {
                        (2u << 16) | spv::OpTypeBool, Boolean });
                }
                if (!Bounds[0])
                {
                    uint32_t Bits[] = { 0x41200000u, 0xc1200000u,
                        0x3f800000u, 0xbf800000u };
                    for (uint32_t I = 0; I < 4; ++I)
                    {
                        Bounds[I] = Next++;
                        Output.insert(Output.begin() + Functions, {
                            (4u << 16) | spv::OpConstant, Float, Bounds[I],
                            Bits[I] });
                    }
                }
                uint32_t Args[4] = {};
                for (uint32_t I = 0; I < Width; ++I)
                {
                    auto X = Width == 1 ? Code[5] : Emit(
                        spv::OpCompositeExtract, Float, { Code[5], I });
                    auto High = Emit(spv::OpFOrdGreaterThanEqual, Boolean,
                        { X, Bounds[0] });
                    auto Low = Emit(spv::OpFOrdLessThanEqual, Boolean,
                        { X, Bounds[1] });
                    auto Safe = Emit(spv::OpSelect, Float,
                        { High, Bounds[0], X });
                    Safe = Emit(spv::OpSelect, Float,
                        { Low, Bounds[1], Safe });
                    auto Y = Emit(spv::OpExtInst, Float,
                        { Standard, GLSLstd450Tanh, Safe });
                    Y = Emit(spv::OpSelect, Float, { High, Bounds[2], Y });
                    Args[I] = Emit(spv::OpSelect, Float,
                        { Low, Bounds[3], Y });
                }
                auto Make = Width == 1 ? spv::OpCopyObject :
                    spv::OpCompositeConstruct;
                Output.insert(Output.end(), {
                    ((3u + Width) << 16) | Make, Code[1], Code[2] });
                Output.insert(Output.end(), Args, Args + Width);
                Trace("SM4 bounded tanh components=%u", Width);
                continue;
            }
            if (Op == spv::OpVariable && Length == 4 &&
                Code[3] == spv::StorageClassWorkgroup)
            {
                Shared.insert(Code[2]);
            }
            if (Op == spv::OpDecorate && Length == 3 &&
                Code[2] == spv::DecorationNoContraction)
            {
                Precise.insert(Code[1]);
            }
            if (Op == spv::OpLoad && Length == 4 && Code[1] == Float &&
                Shared.count(Code[3]))
            {
                Divisors.insert(Code[2]);
            }
            // A shared accumulator may start at zero and change in another
            // phase. FXC can diagnose X4008 on the initial value alone.
            // Keep the original divide for every nonzero bit pattern, even
            // subnormals. For signed zero use the same path as a literal.
            if (Op == spv::OpFDiv && Length == 5 && Code[1] == Float &&
                Divisors.count(Code[4]) && !Precise.count(Code[2]) &&
                Boolean && Unsigned && Functions)
            {
                if (Next > 0x3fffff - 12)
                {
                    return {};
                }
                if (!Unit)
                {
                    Unit = Next++;
                    Absolute = Next++;
                    Exponent = Next++;
                    UnsignedZero = Next++;
                    Output.insert(Output.begin() + Functions, {
                        (4u << 16) | spv::OpConstant, Float, Unit, 0x3f800000,
                        (4u << 16) | spv::OpConstant, Unsigned, Absolute,
                        0x7fffffffu,
                        (4u << 16) | spv::OpConstant, Unsigned, Exponent,
                        0x7f800000u,
                        (4u << 16) | spv::OpConstant, Unsigned, UnsignedZero,
                        0 });
                }
                auto Bits = Emit(spv::OpBitcast, Unsigned, { Code[4] });
                auto Abs = Emit(spv::OpBitwiseAnd, Unsigned,
                    { Bits, Absolute });
                auto Empty = Emit(spv::OpIEqual, Boolean,
                    { Abs, UnsignedZero });
                auto Safe = Emit(spv::OpSelect, Float,
                    { Empty, Unit, Code[4] });
                auto Value = Emit(spv::OpFDiv, Float, { Code[3], Safe });
                auto Sign = Emit(spv::OpBitwiseOr, Unsigned,
                    { Bits, Exponent });
                auto Inv = Emit(spv::OpBitcast, Float, { Sign });
                auto Product = Emit(spv::OpFMul, Float, { Code[3], Inv });
                Output.insert(Output.end(), {
                    (6u << 16) | spv::OpSelect, Float, Code[2], Empty,
                    Product, Value });
                Trace("SM4 shared divisor signed zero guard");
                continue;
            }
            // Integer division by zero has no defined result. Keep FXC
            // from rejecting the entire program when it propagates zero
            // into a divide in an untaken branch (X4010).
            auto Divisor = [&](uint32_t Value)
            {
                if (!DivisorOne)
                {
                    std::vector<uint32_t> Constants;
                    if (!Boolean)
                    {
                        Boolean = Next++;
                        Constants.insert(Constants.end(), {
                            (2u << 16) | spv::OpTypeBool, Boolean });
                    }
                    DivisorZero = Next++;
                    DivisorOne = Next++;
                    Constants.insert(Constants.end(), {
                        (4u << 16) | spv::OpConstant, Unsigned, DivisorZero, 0,
                        (4u << 16) | spv::OpConstant, Unsigned,
                        DivisorOne, 1 });
                    Output.insert(Output.begin() + Functions, Constants.begin(),
                        Constants.end());
                    Functions += Constants.size();
                }
                auto Empty = Emit(spv::OpIEqual, Boolean,
                    { Value, DivisorZero });
                return Emit(spv::OpSelect, Unsigned,
                    { Empty, DivisorOne, Value });
            };
            if (Functions && Length == 5 && Unsigned && Code[1] == Unsigned &&
                (Op == spv::OpUDiv || Op == spv::OpUMod))
            {
                if (Next > 0x3fffff - 5)
                {
                    return {};
                }
                auto Y = Divisor(Code[4]);
                Output.insert(Output.end(), { Code[0], Code[1], Code[2],
                    Code[3], Y });
                continue;
            }
            if (!Functions || Length != 5 ||
                (Op != spv::OpSDiv && Op != spv::OpSMod && Op != spv::OpSRem))
            {
                Output.insert(Output.end(), Code, Code + Length);
                continue;
            }
            auto It = Integers.find(Code[1]);
            bool Raw = It == Integers.end();
            if (Raw && Code[1] != Unsigned && !UnsignedVectors.count(Code[1]))
            {
                return {};
            }
            // Signed arithmetic is selected by the opcode, not by the
            // signedness bit on its integer inputs or result.
            if (Next > 0x3fffff - 2)
            {
                return {};
            }
            if (!SignedWord)
            {
                SignedWord = Next++;
                Output.insert(Output.begin() + Functions, {
                    (4u << 16) | spv::OpTypeInt, SignedWord, 32, 1 });
                Functions += 4;
            }
            if (!Boolean)
            {
                Boolean = Next++;
                Output.insert(Output.begin() + Functions, {
                    (2u << 16) | spv::OpTypeBool, Boolean });
                Functions += 2;
            }
            auto Signed = Raw ? SignedWord : It->second.Scalar;
            auto Width = Raw ? (Code[1] == Unsigned ? 1u :
                UnsignedVectors.at(Code[1])) : It->second.Count;
            uint32_t Needed = 8 + Width * 24;
            if (Next >= 0x3fffff - Needed)
            {
                return {};
            }
            auto& Zero = Zeros[Signed];
            if (!Zero)
            {
                Zero = Next++;
                Output.insert(Output.begin() + Functions, {
                    (4u << 16) | spv::OpConstant, Signed, Zero, 0 });
            }
            auto Magnitude = [&](uint32_t Value, uint32_t Negative)
            {
                uint32_t Bits = Emit(spv::OpBitcast, Unsigned, { Value });
                uint32_t UZero = Emit(spv::OpBitcast, Unsigned, { Zero });
                uint32_t Negated = Emit(spv::OpISub, Unsigned, { UZero, Bits });
                return Emit(spv::OpSelect, Unsigned,
                    { Negative, Negated, Bits });
            };
            uint32_t Values[4] = {};
            for (uint32_t N = 0; N < Width; ++N)
            {
                auto Element = [&](uint32_t Id)
                {
                    auto Value = Width == 1 ? Id : Emit(
                        spv::OpCompositeExtract, Raw ? Unsigned : Signed,
                        { Id, N });
                    return Raw ? Emit(spv::OpBitcast, Signed, { Value }) :
                        Value;
                };
                uint32_t A = Element(Code[3]);
                uint32_t B = Element(Code[4]);
                auto Left = Emit(spv::OpSLessThan, Boolean, { A, Zero });
                auto Right = Emit(spv::OpSLessThan, Boolean, { B, Zero });
                auto Different = Emit(spv::OpLogicalNotEqual, Boolean,
                    { Left, Right });
                uint32_t X = Magnitude(A, Left);
                uint32_t Y = Divisor(Magnitude(B, Right));
                bool Divide = Op == spv::OpSDiv;
                auto Value = Emit(Divide ? spv::OpUDiv : spv::OpUMod,
                    Unsigned, { X, Y });
                auto Positive = Emit(spv::OpBitcast, Signed, { Value });
                auto Negative = Emit(spv::OpISub, Signed, { Zero, Positive });
                auto Result = Emit(spv::OpSelect, Signed,
                    { Divide ? Different : Left, Negative, Positive });
                if (Op == spv::OpSMod)
                {
                    auto Nonzero = Emit(spv::OpINotEqual, Boolean,
                        { Result, Zero });
                    auto Adjust = Emit(spv::OpLogicalAnd, Boolean,
                        { Different, Nonzero });
                    auto Addend = Emit(spv::OpSelect, Signed,
                        { Adjust, B, Zero });
                    Result = Emit(spv::OpIAdd, Signed, { Result, Addend });
                }
                Values[N] = Raw ? Emit(spv::OpBitcast, Unsigned, { Result }) :
                    Result;
            }
            auto Build = Width == 1 ? spv::OpCopyObject :
                spv::OpCompositeConstruct;
            Output.insert(Output.end(), {
                ((3u + Width) << 16) | Build, Code[1], Code[2] });
            Output.insert(Output.end(), Values, Values + Width);
        }
        if (!Factors.empty())
        {
            Output.insert(
                Output.begin() + Functions,
                Factors.begin(),
                Factors.end());
        }
        Output[3] = Next;
        return Output;
    }
}
