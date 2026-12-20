/*
 * PROJECT:    Yukari
 * FILE:       BFloatStorage.h
 * PURPOSE:    Scalar bfloat16 storage and register conversions on SM4
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "ComputeStorage.h"
#include <unordered_set>

namespace Yukari
{
    // Use the low 16 bits of a uint register as the SSA representation.
    // Unlike an FP32 temporary, this preserves the conversion point, even
    // when the rounded value is converted back before reaching a store.
    class BFloatStorage
    {
    private:
        using Words = std::vector<uint32_t>;
        std::unordered_set<uint32_t> m_Arrays;
        Words m_Code;
        Words m_Globals;
        uint32_t m_Unsigned = 0;
        uint32_t m_Boolean = 0;
        uint32_t m_Next = 0;
        uint32_t m_Shift = 0;
        uint32_t m_One = 0;
        uint32_t m_Bias = 0;
        uint32_t m_Quiet = 0;
        uint32_t m_Absolute = 0;
        uint32_t m_Infinity = 0;

        uint32_t Constant(uint32_t Value)
        {
            auto Id = this->m_Next++;
            this->m_Globals.insert(this->m_Globals.end(), {
                (4u << 16) | spv::OpConstant, this->m_Unsigned, Id, Value });
            return Id;
        }

        uint32_t Binary(spv::Op Op, uint32_t Left, uint32_t Right)
        {
            auto Id = this->m_Next++;
            this->m_Code.insert(this->m_Code.end(), {
                (5u << 16) | Op, this->m_Unsigned, Id, Left, Right });
            return Id;
        }

        void Pack(uint32_t Value, uint32_t Result)
        {
            if (!this->m_One)
            {
                if (!this->m_Boolean)
                {
                    this->m_Boolean = this->m_Next++;
                    this->m_Globals.insert(this->m_Globals.end(), {
                        (2u << 16) | spv::OpTypeBool, this->m_Boolean });
                }
                this->m_One = this->Constant(1);
                this->m_Bias = this->Constant(0x7fff);
                this->m_Quiet = this->Constant(0x40);
                this->m_Absolute = this->Constant(0x7fffffff);
                this->m_Infinity = this->Constant(0x7f800000);
            }
            auto Bits = this->m_Next++;
            this->m_Code.insert(this->m_Code.end(), {
                (4u << 16) | spv::OpBitcast, this->m_Unsigned, Bits, Value });
            auto High = this->Binary(spv::OpShiftRightLogical, Bits,
                this->m_Shift);
            auto Odd = this->Binary(spv::OpBitwiseAnd, High, this->m_One);
            auto Bias = this->Binary(spv::OpIAdd, this->m_Bias, Odd);
            auto Rounded = this->Binary(spv::OpIAdd, Bits, Bias);
            auto Even = this->Binary(spv::OpShiftRightLogical, Rounded,
                this->m_Shift);
            // Do not round a NaN to infinity or carry into its sign bit.
            auto Quiet = this->Binary(spv::OpBitwiseOr, High, this->m_Quiet);
            auto Magnitude = this->Binary(spv::OpBitwiseAnd, Bits,
                this->m_Absolute);
            auto Nan = this->m_Next++;
            this->m_Code.insert(this->m_Code.end(), {
                (5u << 16) | spv::OpUGreaterThan, this->m_Boolean, Nan,
                Magnitude, this->m_Infinity,
                (6u << 16) | spv::OpSelect, this->m_Unsigned, Result,
                Nan, Quiet, Even });
        }

    public:
        bool Lower(Words& Source)
        {
            uint32_t Narrow = 0;
            uint32_t Float = 0;
            for (size_t I = 5; I < Source.size(); I += Source[I] >> 16)
            {
                auto C = Source.data() + I;
                auto Op = C[0] & 0xffff;
                if (Op == spv::OpFunction)
                {
                    break;
                }
                if (Op == spv::OpTypeFloat && C[0] >> 16 == 4 &&
                    C[2] == 16 && C[3] == spv::FPEncodingBFloat16KHR)
                {
                    Narrow = C[1];
                }
                if (Op == spv::OpTypeFloat && C[0] >> 16 == 3 && C[2] == 32)
                {
                    Float = C[1];
                }
                if (Op == spv::OpTypeBool && C[0] >> 16 == 2)
                {
                    this->m_Boolean = C[1];
                }
                if (Op == spv::OpTypeInt && C[0] >> 16 == 4 &&
                    C[2] == 32 && !C[3])
                {
                    this->m_Unsigned = C[1];
                }
            }
            if (!Narrow)
            {
                return true;
            }
            this->m_Next = Source[3];
            Words Types(this->m_Next);
            Words Vectors(this->m_Next);
            Words Components(this->m_Next);
            std::unordered_set<uint32_t> Pointers;
            std::unordered_set<uint32_t> Blocks;
            std::unordered_set<uint32_t> Variables;
            auto& Code = this->m_Code;
            Code.assign(Source.begin(), Source.begin() + 5);
            size_t First = 0;
            uint32_t PackCount = 0;
            uint32_t UnpackCount = 0;
            for (size_t I = 5; I < Source.size(); I += Source[I] >> 16)
            {
                auto C = Source.data() + I;
                auto Length = C[0] >> 16;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                if (this->m_Next > 0x3fffff - 20 || Code.size() > (1u << 24))
                {
                    return false;
                }
                if (Op == spv::OpFunction && !First)
                {
                    First = Code.size();
                }
                bool Result;
                bool Typed;
                spv::HasResultAndType(Op, &Result, &Typed);
                if (Typed && Length >= 3)
                {
                    Types.at(C[2]) = C[1];
                }
                if (Op == spv::OpTypeFloat && Length == 4 && C[1] == Narrow)
                {
                    if (!this->m_Unsigned)
                    {
                        this->m_Unsigned = Narrow;
                        Code.insert(Code.end(), { (4u << 16) | spv::OpTypeInt,
                            Narrow, 32, 0 });
                        continue;
                    }
                }
                if (Op == spv::OpExecutionMode && Length == 4 && C[3] == 16 &&
                    (C[2] == spv::ExecutionModeRoundingModeRTZ ||
                        C[2] == spv::ExecutionModeDenormFlushToZero))
                {
                    return false;
                }
                if (Op == spv::OpDecorate && Length >= 3 &&
                    C[2] == spv::DecorationFPRoundingMode &&
                    (Length != 4 || C[3] != spv::FPRoundingModeRTE))
                {
                    return false;
                }
                if (Op == spv::OpTypeRuntimeArray && Length == 3 &&
                    C[2] == Narrow)
                {
                    this->m_Arrays.insert(C[1]);
                    C[2] = this->m_Unsigned;
                }
                if (Op == spv::OpTypeStruct)
                {
                    for (uint32_t K = 2; K < Length; ++K)
                    {
                        if (C[K] == Narrow || Blocks.count(C[K]))
                        {
                            return false;
                        }
                        if (this->m_Arrays.count(C[K]))
                        {
                            if (Length != 3)
                            {
                                return false;
                            }
                            Blocks.insert(C[1]);
                        }
                    }
                }
                if (Op == spv::OpTypePointer && Length == 4 &&
                    (C[3] == Narrow || Blocks.count(C[3])))
                {
                    if (C[2] != spv::StorageClassUniform &&
                        C[2] != spv::StorageClassStorageBuffer)
                    {
                        return false;
                    }
                    if (C[3] == Narrow)
                    {
                        Pointers.insert(C[1]);
                        C[3] = this->m_Unsigned;
                    }
                    else
                    {
                        Blocks.insert(C[1]);
                    }
                }
                if (Op == spv::OpVariable && Length >= 4 && Blocks.count(C[1]))
                {
                    Variables.insert(C[2]);
                }
                if (Op == spv::OpTypeVector && Length == 4)
                {
                    if (C[3] < 2 || C[3] > 4)
                    {
                        return false;
                    }
                    Components.at(C[1]) = C[3];
                    if (C[2] == Narrow)
                    {
                        Vectors.at(C[1]) = C[3];
                        C[2] = this->m_Unsigned;
                    }
                    else if (C[2] != Float)
                    {
                        Components.at(C[1]) = 0;
                    }
                }
                if ((Op == spv::OpTypeArray && Length >= 3 &&
                    (C[2] == Narrow || Vectors.at(C[2]))) ||
                    (Op == spv::OpTypePointer && Length == 4 &&
                        Vectors.at(C[3]) && C[2] != spv::StorageClassFunction))
                {
                    return false;
                }
                // Register-only bitcasts from widened integer components.
                // Shift each half into the high bits before interpreting
                // the result as binary32. No host-visible stride changes.
                if (Op == spv::OpFConvert && Length == 4 &&
                    Vectors.at(Types.at(C[3])))
                {
                    auto Width = Vectors.at(Types.at(C[3]));
                    if (!Float || Components.at(C[1]) != Width ||
                        Vectors.at(C[1]))
                    {
                        return false;
                    }
                    if (!this->m_Shift)
                    {
                        this->m_Shift = this->Constant(16);
                    }
                    Words Values;
                    for (uint32_t K = 0; K < Width; ++K)
                    {
                        auto Part = this->m_Next++;
                        Code.insert(Code.end(), {
                            (5u << 16) | spv::OpCompositeExtract,
                            this->m_Unsigned, Part, C[3], K });
                        auto Bits = this->Binary(spv::OpShiftLeftLogical,
                            Part, this->m_Shift);
                        auto Value = this->m_Next++;
                        Code.insert(Code.end(), {
                            (4u << 16) | spv::OpBitcast, Float, Value, Bits });
                        Values.push_back(Value);
                    }
                    Code.insert(Code.end(), { ((3u + Width) << 16) |
                        spv::OpCompositeConstruct, C[1], C[2] });
                    Code.insert(Code.end(), Values.begin(), Values.end());
                    UnpackCount += Width;
                    continue;
                }
                if (Typed && Length >= 3 && Vectors.at(C[1]) &&
                    Op != spv::OpBitcast && Op != spv::OpCopyObject &&
                    Op != spv::OpLoad)
                {
                    return false;
                }
                if (Typed && Length >= 3 && Pointers.count(C[1]) &&
                    ((Op != spv::OpAccessChain &&
                        Op != spv::OpInBoundsAccessChain) || Length != 6 ||
                        !Variables.count(C[3])))
                {
                    return false;
                }
                if (Op == spv::OpFConvert && Length == 4 &&
                    (C[1] == Narrow || Types.at(C[3]) == Narrow))
                {
                    if (!this->m_Shift)
                    {
                        this->m_Shift = this->Constant(16);
                    }
                    if (C[1] == Narrow && Float && Types.at(C[3]) == Float)
                    {
                        this->Pack(C[3], C[2]);
                        ++PackCount;
                    }
                    else if (C[1] == Float && Types.at(C[3]) == Narrow)
                    {
                        auto Bits = this->Binary(spv::OpShiftLeftLogical,
                            C[3], this->m_Shift);
                        Code.insert(Code.end(), { (4u << 16) | spv::OpBitcast,
                            Float, C[2], Bits });
                        ++UnpackCount;
                    }
                    else
                    {
                        return false;
                    }
                    continue;
                }
                if (Typed && Length >= 3 && C[1] == Narrow)
                {
                    if (!(Op == spv::OpLoad && Length == 4 &&
                        Pointers.count(Types.at(C[3]))) &&
                        !(Op == spv::OpConstant && Length == 4) &&
                        Op != spv::OpConstantNull)
                    {
                        return false;
                    }
                    if (Op == spv::OpConstant)
                    {
                        C[3] &= 0xffffu;
                    }
                    C[1] = this->m_Unsigned;
                }
                if (Op == spv::OpStore && Length >= 3 &&
                    Pointers.count(Types.at(C[1])) &&
                    (Length != 3 || Types.at(C[2]) != Narrow))
                {
                    return false;
                }
                Code.insert(Code.end(), C, C + Length);
            }
            if (!First || (this->m_Arrays.empty() && !UnpackCount))
            {
                return false;
            }
            Code.insert(Code.begin() + First, this->m_Globals.begin(),
                this->m_Globals.end());
            Code[3] = this->m_Next;
            Source.swap(Code);
            Trace("SM4 bfloat16 pack=%u unpack=%u", PackCount, UnpackCount);
            return true;
        }

        bool Map(spirv_cross::CompilerHLSL& Compiler, uint32_t Block,
            ResourceSlot& Slot) const
        {
            auto const& Type = Compiler.get_type(Block);
            if (Type.member_types.size() == 1 &&
                this->m_Arrays.count(Type.member_types[0]))
            {
                if (Compiler.type_struct_member_offset(Type, 0) ||
                    Compiler.type_struct_member_array_stride(Type, 0) != 2)
                {
                    return false;
                }
                Slot.Half = true;
            }
            return true;
        }

        // Validate all slots before changing a possibly shared array type.
        // Emit element indices, not byte offsets: multiplying an invalid
        // index by two must not wrap it back into the descriptor range.
        void IndexArrays(spirv_cross::CompilerHLSL& Compiler) const
        {
            for (auto Array : this->m_Arrays)
            {
                Compiler.set_decoration(Array, spv::DecorationArrayStride, 1);
            }
        }
    };
}
