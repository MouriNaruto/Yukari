/*
 * PROJECT:    Yukari
 * FILE:       Integer16.h
 * PURPOSE:    Preserve narrow integer boundaries in SM4 registers
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "IntegerDivision.h"
#include "Storage16.h"
#include <spirv.hpp>
#include <unordered_map>
#include <vector>

namespace Yukari
{
    // Widen private values, not external interfaces. Keep each definition
    // sign- or zero-extended, so ordinary 32-bit comparisons, indexing and
    // conversion to floating point see the original mathematical value.
    class Integer16
    {
    private:
        using Words = std::vector<uint32_t>;
        struct Type
        {
            uint32_t Scalar = 0;
            uint32_t Count = 1;
            bool Signed = false;
            bool Narrow = false;
        };
        std::vector<Type> Types;
        Words Results;
        Words Globals;
        Words Output;
        uint32_t Next = 0;
        uint32_t Unsigned = 0;
        uint32_t Shift = 0;
        uint32_t Mask = 0;
        uint32_t Operations = 0;
        uint32_t Pairs = 0;

        uint32_t Emit(spv::Op Op, uint32_t ResultType,
            std::initializer_list<uint32_t> Args, uint32_t Id = 0)
        {
            auto& Code = this->Output;
            auto Size = static_cast<uint32_t>(Args.size()) + 3;
            Id = Id ? Id : this->Next++;
            Code.insert(Code.end(), { (Size << 16) | Op, ResultType, Id });
            Code.insert(Code.end(), Args);
            return Id;
        }

        void Join(uint32_t Target, uint32_t Id, Words const& Values)
        {
            auto Make = Values.size() == 1 ? spv::OpCopyObject :
                spv::OpCompositeConstruct;
            auto Length = static_cast<uint32_t>(Values.size()) + 3;
            auto& Code = this->Output;
            Code.insert(Code.end(), { (Length << 16) | Make, Target, Id });
            Code.insert(Code.end(), Values.begin(), Values.end());
        }

        uint32_t Part(Type const& T, uint32_t Value, uint32_t Component)
        {
            return T.Count == 1 ? Value : this->Emit(spv::OpCompositeExtract,
                T.Scalar, { Value, Component });
        }

        uint32_t Extend(Type const& T, uint32_t Value)
        {
            if (!T.Signed)
            {
                return this->Emit(spv::OpBitwiseAnd, T.Scalar,
                    { Value, this->Mask });
            }
            auto High = this->Emit(spv::OpShiftLeftLogical, T.Scalar,
                { Value, this->Shift });
            return this->Emit(spv::OpShiftRightArithmetic, T.Scalar,
                { High, this->Shift });
        }

        // OpBitcast concatenates low components first; widening the type
        // alone would lose both the second half and the original ordering.
        bool Pair(uint32_t const* C, Type const& To, Type const& From)
        {
            if (!To.Scalar || !From.Scalar ||
                To.Count * (To.Narrow ? 1 : 2) !=
                    From.Count * (From.Narrow ? 1 : 2))
            {
                return false;
            }
            Words Values;
            for (uint32_t K = 0; K < To.Count; ++K)
            {
                if (To.Narrow)
                {
                    auto V = this->Part(From, C[3], K / 2);
                    V = this->Emit(spv::OpBitcast, this->Unsigned, { V });
                    if (K & 1)
                    {
                        V = this->Emit(spv::OpShiftRightLogical,
                            this->Unsigned, { V, this->Shift });
                    }
                    V = this->Emit(spv::OpBitcast, To.Scalar, { V });
                    Values.push_back(this->Extend(To, V));
                }
                else
                {
                    auto A = this->Part(From, C[3], 2 * K);
                    auto B = this->Part(From, C[3], 2 * K + 1);
                    A = this->Emit(spv::OpBitcast, this->Unsigned, { A });
                    B = this->Emit(spv::OpBitcast, this->Unsigned, { B });
                    A = this->Emit(spv::OpBitwiseAnd, this->Unsigned,
                        { A, this->Mask });
                    B = this->Emit(spv::OpShiftLeftLogical, this->Unsigned,
                        { B, this->Shift });
                    auto V = this->Emit(spv::OpBitwiseOr, this->Unsigned,
                        { A, B });
                    Values.push_back(this->Emit(spv::OpBitcast, To.Scalar,
                        { V }));
                }
            }
            this->Join(C[1], C[2], Values);
            ++this->Pairs;
            return true;
        }

        // Signedness of a shift or conversion is selected by the opcode,
        // not by the declaration of the source operand.
        uint32_t Operand(uint32_t Value, bool Signed)
        {
            auto Id = this->Results.at(Value);
            auto T = this->Types.at(Id);
            if (!T.Narrow || T.Signed == Signed)
            {
                return Value;
            }
            T.Signed = Signed;
            Words Components;
            for (uint32_t K = 0; K < T.Count; ++K)
            {
                auto PartId = this->Part(T, Value, K);
                Components.push_back(this->Extend(T, PartId));
            }
            if (T.Count == 1)
            {
                return Components.front();
            }
            auto Result = this->Next++;
            this->Join(Id, Result, Components);
            return Result;
        }

        // Widening both operands makes the complete product fit in a
        // single register. Extended multiplication returns both halves
        // in two members, not the high word of a 32-by-32 multiplication.
        void Product(
            uint32_t const* C,
            uint32_t OperandType,
            bool Signed)
        {
            auto const& T = this->Types.at(OperandType);
            auto Left = this->Operand(C[3], Signed);
            auto Right = this->Operand(C[4], Signed);
            Words Low;
            Words High;
            for (uint32_t I = 0; I < T.Count; ++I)
            {
                auto A = this->Part(T, Left, I);
                auto B = this->Part(T, Right, I);
                auto Bits = this->Emit(spv::OpIMul, T.Scalar, { A, B });
                auto Top = this->Emit(
                    spv::OpShiftRightLogical,
                    T.Scalar,
                    { Bits, this->Shift });
                Low.push_back(this->Extend(T, Bits));
                High.push_back(this->Extend(T, Top));
            }
            auto LowResult = this->Next++;
            auto HighResult = this->Next++;
            this->Join(OperandType, LowResult, Low);
            this->Join(OperandType, HighResult, High);
            this->Join(C[1], C[2], { LowResult, HighResult });
            ++this->Operations;
        }

        bool Instruction(uint32_t* C, uint32_t Length, spv::Op Op)
        {
            auto const& To = this->Types.at(C[1]);
            if (Length == 5 && (Op == spv::OpSMulExtended ||
                Op == spv::OpUMulExtended))
            {
                auto Input = this->Results.at(C[3]);
                if (this->Types.at(Input).Narrow)
                {
                    if (Input != this->Results.at(C[4]))
                    {
                        return false;
                    }
                    this->Product(C, Input, Op == spv::OpSMulExtended);
                    return true;
                }
            }
            if ((Length == 5 && (Op == spv::OpShiftRightLogical ||
                Op == spv::OpShiftRightArithmetic)) || (Length == 4 &&
                    (Op == spv::OpConvertSToF || Op == spv::OpConvertUToF ||
                        Op == spv::OpBitCount)))
            {
                C[3] = this->Operand(C[3], Op == spv::OpShiftRightArithmetic ||
                    Op == spv::OpConvertSToF);
            }
            if (Length == 4 && (Op == spv::OpBitcast ||
                Op == spv::OpUConvert || Op == spv::OpSConvert))
            {
                auto const& From = this->Types.at(this->Results.at(C[3]));
                if (Op == spv::OpBitcast && From.Count != To.Count &&
                    (To.Narrow || From.Narrow))
                {
                    return this->Pair(C, To, From);
                }
                if (From.Narrow && !To.Narrow && Op != spv::OpBitcast)
                {
                    if (!To.Scalar || From.Count != To.Count)
                    {
                        return false;
                    }
                    auto Input = this->Operand(C[3], Op == spv::OpSConvert);
                    this->Emit(spv::OpBitcast, C[1], { Input }, C[2]);
                    return true;
                }
            }
            if (!To.Narrow || Op == spv::OpLoad || Op == spv::OpPhi ||
                Op == spv::OpFunctionCall || Op == spv::OpFunctionParameter ||
                Op == spv::OpFunction || Op == spv::OpUndef ||
                Op == spv::OpSelect || Op == spv::OpCopyObject ||
                (Op >= spv::OpVectorExtractDynamic &&
                    Op <= spv::OpCompositeInsert))
            {
                this->Output.insert(this->Output.end(), C, C + Length);
                return true;
            }
            if (Op == spv::OpSConvert || Op == spv::OpUConvert)
            {
                Op = spv::OpBitcast;
            }
            // A widened signed min/max starts its exclusive scan at INT_MAX
            // or INT_MIN. Keep the ordered values in the high half so that
            // the empty prefix also narrows to the correct signed limit.
            bool HighHalf = To.Signed &&
                (Op == spv::OpGroupNonUniformSMin ||
                    Op == spv::OpGroupNonUniformSMax) &&
                Length == 6 &&
                C[4] == spv::GroupOperationExclusiveScan;
            if (HighHalf)
            {
                Words Inputs;
                for (uint32_t K = 0; K < To.Count; ++K)
                {
                    auto V = this->Part(To, C[5], K);
                    Inputs.push_back(this->Emit(
                        spv::OpShiftLeftLogical,
                        To.Scalar,
                        { V, this->Shift }));
                }
                C[5] = this->Next++;
                this->Join(C[1], C[5], Inputs);
            }
            auto Raw = this->Next++;
            auto& Code = this->Output;
            Code.insert(Code.end(), { (Length << 16) | Op, C[1], Raw });
            Code.insert(Code.end(), C + 3, C + Length);
            Words Values;
            for (uint32_t K = 0; K < To.Count; ++K)
            {
                auto V = this->Part(To, Raw, K);
                Values.push_back(HighHalf ? this->Emit(
                    spv::OpShiftRightArithmetic,
                    To.Scalar,
                    { V, this->Shift }) : this->Extend(To, V));
            }
            this->Join(C[1], C[2], Values);
            ++this->Operations;
            return true;
        }

        // Read the original specialization bytes before changing widths.
        // Cross would otherwise expect four bytes for an int16 constant.
        // Fold narrow scalar expressions at their original width, including
        // signed logical shifts, whose upper bits must start at zero.
        bool Specialize(Words& Source, VkSpecializationInfo const* Info)
        {
            using namespace spv;
            using Map = std::unordered_map<uint32_t, uint32_t>;
            Map Width;
            Map Keys;
            Map Values;
            Map Formats;
            std::unordered_set<uint32_t> Signed;
            std::unordered_set<uint32_t> Resolved;
            Words Module(Source.begin(), Source.begin() + 5);
            for (size_t I = 5; I < Source.size(); I += Source[I] >> 16)
            {
                auto C = Source.data() + I;
                auto N = C[0] >> 16;
                auto Code = C[0] & 0xffff;
                if (Code == OpFunction)
                {
                    Module.insert(Module.end(), Source.begin() + I,
                        Source.end());
                    break;
                }
                if (Code == OpDecorate && N == 4 && C[2] == DecorationSpecId)
                {
                    Keys[C[1]] = C[3];
                }
                if (Code == OpTypeInt && N == 4 &&
                    (C[2] == 16 || C[2] == 32))
                {
                    Width[C[1]] = C[2];
                    if (C[3])
                    {
                        Signed.insert(C[1]);
                    }
                }
                bool Literal = (Code == OpSpecConstant || Code == OpConstant)
                    && N == 4;
                bool Expr = Code == OpSpecConstantOp && (N == 5 || N == 6);
                if ((!Literal && !Expr) || !Width.count(C[1]))
                {
                    Module.insert(Module.end(), C, C + N);
                    continue;
                }
                auto Bits = Width.at(C[1]);
                auto Value = C[3];
                bool Fold = Bits == 16;
                if (Literal && Info && Keys.count(C[2]))
                {
                    auto Key = Keys.at(C[2]);
                    for (uint32_t K = 0; K < Info->mapEntryCount; ++K)
                    {
                        auto const& E = Info->pMapEntries[K];
                        if (E.constantID != Key)
                        {
                            continue;
                        }
                        if (E.size != Bits / 8 || E.offset > Info->dataSize ||
                            E.size > Info->dataSize - E.offset)
                        {
                            return false;
                        }
                        auto Data = static_cast<uint8_t const*>(Info->pData);
                        Value = 0;
                        ::memcpy(&Value, Data + E.offset, E.size);
                        if (Fold)
                        {
                            Trace("Specialization id=%u bits=%u", Key, Value);
                        }
                    }
                }
                if (Expr)
                {
                    Fold |= Formats[C[4]] == 16 ||
                        (N == 6 && Formats[C[5]] == 16);
                    if (!Fold)
                    {
                        Module.insert(Module.end(), C, C + N);
                        continue;
                    }
                    if (!Values.count(C[4]) ||
                        (N == 6 && !Values.count(C[5])))
                    {
                        return false;
                    }
                    auto A = Values.at(C[4]);
                    auto B = N == 6 ? Values.at(C[5]) : 0u;
                    auto Limit = Formats.at(C[4]) == 16 ? 65535u : UINT32_MAX;
                    switch (C[3])
                    {
                    case OpSConvert:
                        Value = Limit == 65535u && (A & 0x8000u) ?
                            A | 0xffff0000u : A;
                        break;
                    case OpUConvert: Value = A & Limit; break;
                    case OpIAdd: Value = A + B; break;
                    case OpISub: Value = A - B; break;
                    case OpIMul: Value = A * B; break;
                    case OpSNegate: Value = 0u - A; break;
                    case OpShiftLeftLogical: Value = A << (B & 31); break;
                    case OpShiftRightLogical:
                        Value = (A & Limit) >> (B & 31);
                        break;
                    case OpShiftRightArithmetic:
                        if (Limit == 65535u && (A & 0x8000u))
                        {
                            A |= 0xffff0000u;
                        }
                        Value = static_cast<int32_t>(A) >> (B & 31);
                        break;
                    case OpBitwiseAnd: Value = A & B; break;
                    case OpBitwiseOr: Value = A | B; break;
                    case OpBitwiseXor: Value = A ^ B; break;
                    case OpNot: Value = ~A; break;
                    default: return false;
                    }
                }
                if (Bits == 16)
                {
                    Value &= 65535u;
                    if (Signed.count(C[1]) && (Value & 0x8000u))
                    {
                        Value |= 0xffff0000u;
                    }
                }
                Values[C[2]] = Value;
                Formats[C[2]] = Bits;
                if (Fold)
                {
                    Resolved.insert(C[2]);
                    Module.insert(Module.end(), { (4u << 16) | OpConstant,
                        C[1], C[2], Value });
                }
                else
                {
                    Module.insert(Module.end(), C, C + N);
                }
            }
            Source.resize(5);
            for (size_t I = 5; I < Module.size(); I += Module[I] >> 16)
            {
                auto C = Module.data() + I;
                if ((C[0] & 0xffff) != OpDecorate || C[0] >> 16 != 4 ||
                    C[2] != DecorationSpecId || !Resolved.count(C[1]))
                {
                    Source.insert(Source.end(), C, C + (C[0] >> 16));
                }
            }
            return true;
        }

    public:
        bool Lower(
            Words& Source,
            VkSpecializationInfo const* Info,
            BufferArrays const& Arrays)
        {
            if (!this->Specialize(Source, Info))
            {
                return false;
            }
            bool Needed = false;
            for (size_t I = 5; I < Source.size(); I += Source[I] >> 16)
            {
                auto C = Source.data() + I;
                if ((C[0] & 0xffff) == spv::OpTypeInt && C[0] >> 16 == 4)
                {
                    Needed |= C[2] == 16;
                    if (C[2] == 32 && !C[3])
                    {
                        this->Unsigned = C[1];
                    }
                }
            }
            if (!Needed)
            {
                return true;
            }
            this->Next = Source[3];
            this->Types.resize(this->Next);
            this->Results.resize(this->Next);
            if (!this->Unsigned)
            {
                this->Unsigned = this->Next++;
                this->Globals.insert(this->Globals.end(), {
                    (4u << 16) | spv::OpTypeInt, this->Unsigned, 32, 0 });
            }
            this->Shift = this->Next++;
            this->Mask = this->Next++;
            this->Globals.insert(this->Globals.end(), {
                (4u << 16) | spv::OpConstant, this->Unsigned, this->Shift, 16,
                (4u << 16) | spv::OpConstant, this->Unsigned, this->Mask,
                0xffff });
            auto& Code = this->Output;
            Code.assign(Source.begin(), Source.begin() + 5);
            bool Function = false;
            std::unordered_set<uint32_t> Packed;
            std::unordered_set<uint32_t> External;
            for (size_t I = 5; I < Source.size(); I += Source[I] >> 16)
            {
                auto C = Source.data() + I;
                auto Length = C[0] >> 16;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                if (this->Next > 0x3fffff - 64 || Code.size() > (1u << 24))
                {
                    return false;
                }
                bool Result;
                bool Typed;
                spv::HasResultAndType(Op, &Result, &Typed);
                if (Typed && Length >= 3)
                {
                    // Unused pointer types can survive storage lowering.
                    // No live access may use the widened interface layout.
                    if (External.count(C[1]) &&
                        !(Op == spv::OpVariable && Arrays.IsSplit(C[2])))
                    {
                        return false;
                    }
                    this->Results.at(C[2]) = C[1];
                }
                if (Op == spv::OpFunction && !Function)
                {
                    Function = true;
                    Code.insert(Code.end(), this->Globals.begin(),
                        this->Globals.end());
                }
                if (Function && Typed && Length >= 3)
                {
                    if (!this->Instruction(C, Length, Op))
                    {
                        return false;
                    }
                    continue;
                }
                if (Op == spv::OpTypeInt && Length == 4 && C[2] == 16)
                {
                    this->Types.at(C[1]) = { C[1], 1, C[3] != 0, true };
                    C[2] = 32;
                }
                else if ((Op == spv::OpTypeInt || Op == spv::OpTypeFloat) &&
                    Length >= 3 && C[2] == 32)
                {
                    this->Types.at(C[1]).Scalar = C[1];
                }
                else if (Op == spv::OpTypeVector && Length == 4)
                {
                    if (C[3] < 2 || C[3] > 4)
                    {
                        return false;
                    }
                    auto& T = this->Types.at(C[1]);
                    T = this->Types.at(C[2]);
                    T.Count = C[3];
                }
                if ((Op == spv::OpTypeInt || Op == spv::OpTypeVector) &&
                    Length == 4 && this->Types.at(C[1]).Narrow)
                {
                    Packed.insert(C[1]);
                }
                if ((Op == spv::OpTypeArray ||
                    Op == spv::OpTypeRuntimeArray ||
                    Op == spv::OpTypeMatrix) && Length >= 3 &&
                    Packed.count(C[2]))
                {
                    Packed.insert(C[1]);
                }
                if (Op == spv::OpTypeStruct)
                {
                    for (uint32_t K = 2; K < Length; ++K)
                    {
                        if (Packed.count(C[K]))
                        {
                            Packed.insert(C[1]);
                            break;
                        }
                    }
                }
                if (Op == spv::OpTypePointer && Length == 4 &&
                    Packed.count(C[3]) &&
                    C[2] != spv::StorageClassPrivate &&
                    C[2] != spv::StorageClassWorkgroup &&
                    C[2] != spv::StorageClassFunction)
                {
                    External.insert(C[1]);
                }
                Code.insert(Code.end(), C, C + Length);
            }
            Code[3] = this->Next;
            Source.swap(Code);
            Trace("SM4 integer16 operations=%u bitPairs=%u", this->Operations,
                this->Pairs);
            return true;
        }
    };

    inline std::vector<uint32_t> LowerShader(
        uint32_t const* Words,
        size_t Count,
        VkPipelineShaderStageCreateInfo const& Stage,
        BufferArrays& Arrays,
        bool Enabled,
        uint32_t& HalfBlock)
    {
        if (Count < 5 || !Words[3] || Words[3] > 0x3fffff)
        {
            return {};
        }
        bool Narrow = false;
        bool Half = false;
        for (size_t I = 5; I < Count; I += Words[I] >> 16)
        {
            auto N = Words[I] >> 16;
            if (!N || N > Count - I)
            {
                return {};
            }
            auto Op = Words[I] & 0xffff;
            Narrow |= Op == spv::OpTypeInt && N == 4 && Words[I + 2] == 16;
            Half |= Op == spv::OpTypeFloat && N == 3 && Words[I + 2] == 16;
        }
        std::vector<uint32_t> Input;
        if (Narrow || Half)
        {
            // Int16 also permits 16-bit types without an explicit storage
            // capability. Check the actual interface and the device request.
            Input.assign(Words, Words + Count);
            Storage16 Layout;
            bool Compute = Stage.stage == VK_SHADER_STAGE_COMPUTE_BIT;
            if (!Arrays.Split(Input, Compute) ||
                !Layout.Lower(Input) ||
                (Layout.RawBlock && !Enabled))
            {
                Trace("Unsupported or disabled 16-bit storage access");
                return {};
            }
            HalfBlock = Layout.RawBlock;
            if (!Integer16().Lower(Input, Stage.pSpecializationInfo, Arrays))
            {
                return {};
            }
            Words = Input.data();
            Count = Input.size();
        }
        return LowerArithmetic(Words, Count);
    }
}
