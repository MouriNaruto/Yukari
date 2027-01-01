/*
 * PROJECT:    Yukari
 * FILE:       Storage16.h
 * PURPOSE:    Lower storage buffer layouts to independent halfword accesses
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "BufferArrays.h"
#include <stdexcept>

namespace Yukari
{
    // Resolve the physical layout before Integer16 widens register types.
    // The internal raw block has unit stride: its offsets, lengths and
    // journal addresses count R16 elements, not HLSL byte addresses.
    class Storage16
    {
        using Words = std::vector<uint32_t>;
        using Map = std::unordered_map<uint32_t, uint32_t>;
        using Instruction = uint32_t const*;

        struct Address
        {
            uint32_t Variable = 0;
            uint32_t Type = 0;
            uint32_t Index = 0;
            uint32_t MatrixStride = 0;
            uint32_t VectorStride = 0;
            bool RowMajor = false;
            bool Volatile = false;
        };

        std::unordered_map<uint32_t, Instruction> m_Types;
        std::unordered_map<uint32_t, Address> m_Addresses;
        std::unordered_set<uint32_t> m_Half;
        std::unordered_set<uint32_t> m_Truncate;
        std::unordered_set<uint32_t> m_LocalBlocks;
        Map m_Literals;
        Map m_Constants;
        Words m_Results;
        Words m_Globals;
        Words m_Code;
        uint32_t m_Next = 0;
        uint32_t m_Unsigned = 0;
        uint32_t m_Boolean = 0;
        uint32_t m_Pointer = 0;
        uint32_t m_Leaves = 0;
        bool m_RoundToZero = false;

        uint32_t Id()
        {
            if (this->m_Next >= 0x3fffff || this->m_Code.size() >= (1u << 24))
            {
                throw std::length_error("Storage interface too large");
            }
            return this->m_Next++;
        }

        uint32_t Constant(uint32_t Value)
        {
            auto& Id = this->m_Constants[Value];
            if (!Id)
            {
                Id = this->Id();
                this->m_Globals.insert(this->m_Globals.end(), {
                    (4u << 16) | spv::OpConstant, this->m_Unsigned, Id,
                    Value });
            }
            return Id;
        }

        uint32_t Emit(
            spv::Op Op,
            uint32_t Type,
            std::initializer_list<uint32_t> Arguments,
            uint32_t Result = 0)
        {
            auto Size = static_cast<uint32_t>(Arguments.size()) + 3;
            auto& Code = this->m_Code;
            Result = Result ? Result : this->Id();
            Code.insert(Code.end(), { (Size << 16) | Op, Type, Result });
            Code.insert(Code.end(), Arguments);
            return Result;
        }

        uint32_t Binary(
            spv::Op Op,
            uint32_t Value,
            uint32_t Literal)
        {
            return this->Emit(
                Op,
                this->m_Unsigned,
                { Value, this->Constant(Literal) });
        }

        uint32_t SelectLess(
            uint32_t Value,
            uint32_t Limit,
            uint32_t Below,
            uint32_t Other)
        {
            auto Less = this->Emit(
                spv::OpULessThan,
                this->m_Boolean,
                { Value, this->Constant(Limit) });
            return this->Emit(
                spv::OpSelect,
                this->m_Unsigned,
                { Less, Below, Other });
        }

        void Join(
            uint32_t Type,
            uint32_t Result,
            Words const& Values)
        {
            auto Count = static_cast<uint32_t>(Values.size()) + 3;
            auto& Code = this->m_Code;
            Code.insert(Code.end(), {
                (Count << 16) | spv::OpCompositeConstruct, Type, Result });
            Code.insert(Code.end(), Values.begin(), Values.end());
        }

        // Binary16 subnormals are normal binary32 multiples of 2^-24.
        // Keep the sign out of the floating-point operation, including -0.
        uint32_t Unpack(
            uint32_t Value,
            uint32_t Float)
        {
            auto U = this->m_Unsigned;
            auto Bits = this->Emit(spv::OpUConvert, U, { Value });
            auto Sign = this->Binary(spv::OpBitwiseAnd, Bits, 0x8000);
            Sign = this->Binary(spv::OpShiftLeftLogical, Sign, 16);
            auto M = this->Binary(spv::OpBitwiseAnd, Bits, 0x7fff);
            auto Bias = this->SelectLess(
                M,
                0x7c00,
                this->Constant(0x38000000),
                this->Constant(0x70000000));
            auto Normal = this->Binary(spv::OpShiftLeftLogical, M, 13);
            Normal = this->Emit(spv::OpIAdd, U, { Normal, Bias });
            auto Scale = this->Emit(
                spv::OpBitcast,
                Float,
                { this->Constant(0x33800000) });
            auto Small = this->Emit(spv::OpConvertUToF, Float, { M });
            Small = this->Emit(spv::OpFMul, Float, { Small, Scale });
            Small = this->Emit(spv::OpBitcast, U, { Small });
            auto Result = this->SelectLess(M, 0x400, Small, Normal);
            Result = this->Emit(spv::OpBitwiseOr, U, { Sign, Result });
            return this->Emit(spv::OpBitcast, Float, { Result });
        }

        // For exponent fields 102..112 the implicit leading bit enters
        // the subnormal significand. Clamp the shift even on untaken arms.
        uint32_t Pack(
            uint32_t Value,
            uint32_t Half,
            bool Truncate)
        {
            auto U = this->m_Unsigned;
            auto Bits = this->Emit(spv::OpBitcast, U, { Value });
            auto Sign = this->Binary(spv::OpShiftRightLogical, Bits, 16);
            Sign = this->Binary(spv::OpBitwiseAnd, Sign, 0x8000);
            auto M = this->Binary(spv::OpBitwiseAnd, Bits, 0x7fffffff);
            auto Exponent = this->Binary(spv::OpShiftRightLogical, M, 23);
            auto Mantissa = this->Binary(spv::OpBitwiseAnd, M, 0x7fffff);
            Mantissa = this->Binary(spv::OpBitwiseOr, Mantissa, 0x800000);
            auto Shift = this->Emit(
                spv::OpISub,
                U,
                { this->Constant(126), Exponent });
            Shift = this->Binary(spv::OpBitwiseAnd, Shift, 31);
            Shift = this->SelectLess(Exponent, 113, Shift, this->Constant(13));
            auto Normal = this->Binary(spv::OpISub, M, 0x38000000);
            auto Raw = this->SelectLess(Exponent, 113, Mantissa, Normal);
            if (!Truncate)
            {
                auto Odd = this->Emit(
                    spv::OpShiftRightLogical,
                    U,
                    { Raw, Shift });
                Odd = this->Binary(spv::OpBitwiseAnd, Odd, 1);
                auto Unit = this->Emit(
                    spv::OpShiftLeftLogical,
                    U,
                    { this->Constant(1), Shift });
                auto Bias = this->Binary(spv::OpShiftRightLogical, Unit, 1);
                Bias = this->Binary(spv::OpISub, Bias, 1);
                Bias = this->Emit(spv::OpIAdd, U, { Bias, Odd });
                Raw = this->Emit(spv::OpIAdd, U, { Raw, Bias });
            }
            auto Rounded = this->Emit(
                spv::OpShiftRightLogical,
                U,
                { Raw, Shift });
            Rounded = this->SelectLess(
                Exponent,
                102,
                this->Constant(0),
                Rounded);
            auto Special = this->SelectLess(
                M,
                0x7f800001,
                this->Constant(0x7c00),
                this->Constant(0x7e00));
            if (Truncate)
            {
                Special = this->SelectLess(
                    Exponent,
                    255,
                    this->Constant(0x7bff),
                    Special);
            }
            auto Result = this->SelectLess(Exponent, 143, Rounded, Special);
            Result = this->Emit(spv::OpBitwiseOr, U, { Sign, Result });
            return this->Emit(spv::OpUConvert, Half, { Result });
        }

        bool Convert(Instruction C)
        {
            auto From = this->m_Results.at(C[3]);
            auto To = C[1];
            auto A = this->m_Types.at(From);
            auto B = this->m_Types.at(To);
            uint32_t Count = 1;
            if ((A[0] & 0xffff) == spv::OpTypeVector)
            {
                if ((B[0] & 0xffff) != spv::OpTypeVector || A[3] != B[3])
                {
                    return false;
                }
                From = A[2];
                To = B[2];
                Count = A[3];
            }
            auto Pack = this->m_Half.count(To) != 0;
            auto Float = this->m_Types.at(Pack ? From : To);
            if (Float[0] != ((3u << 16) | spv::OpTypeFloat) || Float[2] != 32)
            {
                return false;
            }
            bool Truncate = this->m_RoundToZero ||
                this->m_Truncate.count(C[2]);
            Words Parts;
            for (uint32_t I = 0; I < Count; ++I)
            {
                auto Value = Count == 1 ? C[3] : this->Emit(
                    spv::OpCompositeExtract,
                    From,
                    { C[3], I });
                Parts.push_back(Pack ? this->Pack(Value, To, Truncate) :
                    this->Unpack(Value, To));
            }
            if (Count == 1)
            {
                this->Emit(spv::OpCopyObject, To, { Parts[0] }, C[2]);
            }
            else
            {
                this->Join(C[1], C[2], Parts);
            }
            return true;
        }

        // Saturate before a large or negative dynamic index can wrap the
        // product into a valid descriptor. Both addends are at most Limit.
        void Offset(
            Address& Target,
            uint32_t Bytes,
            uint32_t Index = 0)
        {
            constexpr uint32_t Limit = MaxStorageBytes / 2;
            if (Bytes & 1)
            {
                throw std::invalid_argument("Misaligned storage member");
            }
            auto Step = std::min(Bytes / 2, Limit);
            if (!Step)
            {
                return;
            }
            uint32_t Delta = 0;
            if (!Index || this->m_Literals.count(Index))
            {
                auto N = Index ? this->m_Literals.at(Index) : 1u;
                if (!N)
                {
                    return;
                }
                Delta = this->Constant(N > Limit / Step ? Limit : Step * N);
            }
            else
            {
                auto Type = this->m_Results.at(Index);
                auto Integer = this->m_Types.at(Type);
                if (Integer[0] != ((4u << 16) | spv::OpTypeInt) ||
                    (Integer[2] != 32 && Integer[2] != 16))
                {
                    throw std::invalid_argument("Unsupported storage index");
                }
                auto U = this->m_Unsigned;
                auto N = Type == U ? Index : this->Emit(
                    Integer[2] == 32 ? spv::OpBitcast :
                        Integer[3] ? spv::OpSConvert : spv::OpUConvert,
                    U,
                    { Index });
                auto Product = Step == 1 ? N :
                    this->Binary(spv::OpIMul, N, Step);
                Delta = this->SelectLess(
                    N,
                    Limit / Step + 1,
                    Product,
                    this->Constant(Limit));
            }
            if (Target.Index)
            {
                auto Sum = this->Emit(
                    spv::OpIAdd,
                    this->m_Unsigned,
                    { Target.Index, Delta });
                auto Maximum = this->Constant(Limit);
                Delta = this->SelectLess(Sum, Limit, Sum, Maximum);
            }
            Target.Index = Delta;
        }

        void Step(
            spirv_cross::Compiler const& Layout,
            Address& Target,
            uint32_t Index)
        {
            auto Type = Target.Type;
            auto T = this->m_Types.at(Type);
            switch (T[0] & 0xffff)
            {
            case spv::OpTypeStruct:
            {
                auto Member = this->m_Literals.at(Index);
                auto const& Block = Layout.get_type(Type);
                if (Member >= Block.member_types.size())
                {
                    throw std::out_of_range("Storage member index");
                }
                Target.Type = Block.member_types[Member];
                auto Bytes = Layout.type_struct_member_offset(Block, Member);
                this->Offset(Target, Bytes);
                Target.Volatile |= Layout.has_member_decoration(
                    Type,
                    Member,
                    spv::DecorationVolatile);
                Target.RowMajor = Layout.has_member_decoration(
                    Type,
                    Member,
                    spv::DecorationRowMajor);
                Target.MatrixStride = Layout.get_member_decoration(
                    Type,
                    Member,
                    spv::DecorationMatrixStride);
                return;
            }
            case spv::OpTypeArray:
            case spv::OpTypeRuntimeArray:
            {
                auto Stride = Layout.get_decoration(
                    Type,
                    spv::DecorationArrayStride);
                if (!Stride)
                {
                    throw std::invalid_argument("Missing array stride");
                }
                this->Offset(Target, Stride, Index);
                break;
            }
            case spv::OpTypeMatrix:
            {
                auto Scalar = this->m_Types.at(T[2])[2];
                auto Unit = this->m_Types.at(Scalar)[2] / 8;
                if (!Target.MatrixStride)
                {
                    throw std::invalid_argument("Missing matrix stride");
                }
                Target.VectorStride = Target.RowMajor ? Target.MatrixStride :
                    Unit;
                auto Stride = Target.RowMajor ? Unit : Target.MatrixStride;
                this->Offset(Target, Stride, Index);
                break;
            }
            case spv::OpTypeVector:
                this->Offset(
                    Target,
                    Target.VectorStride ? Target.VectorStride :
                        this->m_Types.at(T[2])[2] / 8,
                    Index);
                break;
            default:
                throw std::invalid_argument("Invalid storage access chain");
            }
            Target.Type = T[2];
        }

        uint32_t Length(
            spirv_cross::Compiler const& Layout,
            Address const& Target,
            uint32_t Member)
        {
            auto const& Block = Layout.get_type(Target.Type);
            auto Offset = Layout.type_struct_member_offset(Block, Member);
            auto Stride = Layout.type_struct_member_array_stride(
                Block,
                Member);
            if (!Stride || ((Offset | Stride) & 1))
            {
                throw std::invalid_argument("Invalid storage array length");
            }
            auto Count = this->Emit(
                spv::OpArrayLength,
                this->m_Unsigned,
                { Target.Variable, 0 });
            if (Offset)
            {
                auto Rest = this->Binary(spv::OpISub, Count, Offset / 2);
                Count = this->SelectLess(
                    Count,
                    Offset / 2,
                    this->Constant(0),
                    Rest);
            }
            return Stride == 2 ? Count :
                this->Binary(spv::OpUDiv, Count, Stride / 2);
        }

        uint32_t Pointer(
            Address const& Target,
            uint32_t Index)
        {
            return this->Emit(
                spv::OpAccessChain,
                this->m_Pointer,
                { Target.Variable, this->Constant(0), Index });
        }

        // Hints concerning the original alignment and cache policy do not
        // describe an individual halfword. Keep volatile loads and stores
        // distinct, and reject memory semantics we cannot reproduce here.
        bool AccessFlags(
            Address& Target,
            Instruction C,
            uint32_t Required) const
        {
            auto Count = C[0] >> 16;
            if (Count == Required)
            {
                return true;
            }
            constexpr uint32_t Aligned = spv::MemoryAccessAlignedMask;
            constexpr uint32_t Volatile = spv::MemoryAccessVolatileMask;
            constexpr uint32_t Supported = Aligned | Volatile |
                spv::MemoryAccessNontemporalMask;
            auto Flags = C[Required];
            Target.Volatile |= (Flags & Volatile) != 0;
            return !(Flags & ~Supported) &&
                Count == Required + ((Flags & Aligned) ? 2u : 1u);
        }

        // A mixed block uses the same R16 view for its 32-bit members.
        // Require both halves of a wide scalar to be in bounds together.
        bool Scalar(
            Address const& Target,
            uint32_t Value,
            bool Load)
        {
            auto T = this->m_Types.at(Target.Type);
            auto Width = T[2];
            if ((Width != 16 && Width != 32) || ++this->m_Leaves > 65536)
            {
                return false;
            }
            auto U = this->m_Unsigned;
            auto Index = Target.Index ? Target.Index : this->Constant(0);
            uint32_t Next = 0;
            if (Width == 32)
            {
                auto Count = this->Emit(
                    spv::OpArrayLength,
                    U,
                    { Target.Variable, 0 });
                Next = this->Binary(spv::OpIAdd, Index, 1);
                auto Inside = this->Emit(
                    spv::OpULessThan,
                    this->m_Boolean,
                    { Next, Count });
                Index = this->Emit(spv::OpSelect, U, { Inside, Index, Count });
            }
            auto Low = this->Pointer(Target, Index);
            auto High = Next ? this->Pointer(Target, Next) : 0;
            if (Load)
            {
                auto Read = [&](uint32_t Location)
                {
                    return Target.Volatile ? this->Emit(
                        spv::OpLoad,
                        U,
                        { Location, spv::MemoryAccessVolatileMask }) :
                        this->Emit(spv::OpLoad, U, { Location });
                };
                auto Bits = Read(Low);
                if (High)
                {
                    auto Top = Read(High);
                    Top = this->Binary(spv::OpShiftLeftLogical, Top, 16);
                    Bits = this->Emit(spv::OpBitwiseOr, U, { Bits, Top });
                }
                this->Emit(
                    Width == 32 ? spv::OpBitcast : spv::OpUConvert,
                    Target.Type,
                    { Bits },
                    Value);
            }
            else
            {
                auto Bits = this->Emit(
                    Width == 32 ? spv::OpBitcast : spv::OpUConvert,
                    U,
                    { Value });
                auto Write = [&](
                    uint32_t Location,
                    uint32_t Half)
                {
                    auto& Code = this->m_Code;
                    auto Size = Target.Volatile ? 4u : 3u;
                    Code.insert(Code.end(), {
                        (Size << 16) | spv::OpStore, Location, Half });
                    if (Target.Volatile)
                    {
                        Code.push_back(spv::MemoryAccessVolatileMask);
                    }
                };
                Write(Low, this->Binary(spv::OpBitwiseAnd, Bits, 0xffff));
                if (High)
                {
                    auto Top = this->Binary(
                        spv::OpShiftRightLogical,
                        Bits,
                        16);
                    Write(High, Top);
                }
            }
            return true;
        }

        bool Transfer(
            spirv_cross::Compiler const& Layout,
            Address const& Target,
            uint32_t Value,
            bool Load,
            uint32_t Depth = 0)
        {
            auto T = this->m_Types.at(Target.Type);
            uint32_t Count = 0;
            switch (T[0] & 0xffff)
            {
            case spv::OpTypeInt:
            case spv::OpTypeFloat:
                return this->Scalar(Target, Value, Load);
            case spv::OpTypeVector:
            case spv::OpTypeMatrix:
                Count = T[3];
                break;
            case spv::OpTypeStruct:
                Count = (T[0] >> 16) - 2;
                if (Target.Type == this->m_Addresses.at(Target.Variable).Type)
                {
                    this->m_LocalBlocks.insert(Target.Type);
                }
                break;
            case spv::OpTypeArray:
                Count = this->m_Literals.at(T[3]);
                break;
            default:
                return false;
            }
            if (!Count || Count > 4096 || Depth >= 32)
            {
                return false;
            }
            Words Members;
            for (uint32_t I = 0; I < Count; ++I)
            {
                auto Member = Target;
                auto Id = this->Constant(I);
                this->m_Literals[Id] = I;
                this->Step(Layout, Member, Id);
                auto Part = Load ? this->Id() : this->Emit(
                    spv::OpCompositeExtract,
                    Member.Type,
                    { Value, I });
                if (!this->Transfer(Layout, Member, Part, Load, Depth + 1))
                {
                    return false;
                }
                if (Load)
                {
                    Members.push_back(Part);
                }
            }
            if (Load)
            {
                this->Join(Target.Type, Value, Members);
            }
            return true;
        }

        bool Access(
            spirv_cross::Compiler const& Layout,
            Instruction C,
            spv::Op Op,
            uint32_t Size)
        {
            auto& Addresses = this->m_Addresses;
            if (Size >= 4 && Addresses.count(C[3]) &&
                (Op == spv::OpAccessChain ||
                    Op == spv::OpInBoundsAccessChain ||
                    Op == spv::OpCopyObject))
            {
                auto Target = Addresses.at(C[3]);
                for (uint32_t K = 4; K < Size; ++K)
                {
                    this->Step(Layout, Target, C[K]);
                }
                if (this->m_Types.at(C[1])[3] != Target.Type)
                {
                    return false;
                }
                Addresses[C[2]] = Target;
                return true;
            }
            if (Op == spv::OpArrayLength && Size == 5 && Addresses.count(C[3]))
            {
                auto Count = this->Length(Layout, Addresses.at(C[3]), C[4]);
                this->Emit(spv::OpCopyObject, C[1], { Count }, C[2]);
                return true;
            }
            if (Op == spv::OpLoad && Size >= 4 && Addresses.count(C[3]))
            {
                auto Target = Addresses.at(C[3]);
                return Target.Type == C[1] &&
                    this->AccessFlags(Target, C, 4) &&
                    this->Transfer(Layout, Target, C[2], true);
            }
            if (Op == spv::OpStore && Size >= 3 && Addresses.count(C[1]))
            {
                auto Target = Addresses.at(C[1]);
                return Target.Type == this->m_Results.at(C[2]) &&
                    this->AccessFlags(Target, C, 3) &&
                    this->Transfer(Layout, Target, C[2], false);
            }
            if (Op == spv::OpCopyMemory && Size == 3 &&
                (Addresses.count(C[1]) || Addresses.count(C[2])))
            {
                auto Value = this->Id();
                auto Id = Addresses.count(C[1]) ? C[1] : C[2];
                auto Type = Addresses.at(Id).Type;
                if (Addresses.count(C[2]))
                {
                    auto const& From = Addresses.at(C[2]);
                    if (!this->Transfer(Layout, From, Value, true))
                    {
                        return false;
                    }
                }
                else
                {
                    this->Emit(spv::OpLoad, Type, { C[2] }, Value);
                }
                if (Addresses.count(C[1]))
                {
                    auto const& To = Addresses.at(C[1]);
                    return this->Transfer(Layout, To, Value, false);
                }
                this->m_Code.insert(this->m_Code.end(), {
                    (3u << 16) | spv::OpStore, C[1], Value });
                return true;
            }
            if (Op == spv::OpFConvert && Size == 4 &&
                (this->m_Half.count(C[1]) ||
                    this->m_Half.count(this->m_Results.at(C[3]))))
            {
                return this->Convert(C);
            }
            // Do not let a pointer escape into an unlowered operation.
            if ((Op == spv::OpFunctionCall && Size > 4) ||
                Op == spv::OpPtrAccessChain ||
                Op == spv::OpInBoundsPtrAccessChain ||
                Op == spv::OpCopyMemory || Op == spv::OpCopyMemorySized ||
                (Op >= spv::OpAtomicLoad && Op <= spv::OpAtomicXor))
            {
                uint32_t First = Op == spv::OpFunctionCall ? 4 : 1;
                for (uint32_t K = First; K < Size; ++K)
                {
                    if (Addresses.count(C[K]))
                    {
                        return false;
                    }
                }
            }
            this->m_Code.insert(this->m_Code.end(), C, C + Size);
            return true;
        }

    public:
        uint32_t RawBlock = 0;

        bool Lower(Words& Input)
        {
            this->m_Next = Input[3];
            this->m_Results.resize(this->m_Next);
            std::unordered_set<uint32_t> Narrow;
            size_t First = 0;
            for (size_t I = 5; I < Input.size(); I += Input[I] >> 16)
            {
                auto C = Input.data() + I;
                auto Size = C[0] >> 16;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                if (Op == spv::OpFunction && !First)
                {
                    First = I;
                }
                bool Result;
                bool Typed;
                spv::HasResultAndType(Op, &Result, &Typed);
                if (Typed && Size >= 3)
                {
                    this->m_Results.at(C[2]) = C[1];
                }
                if (First)
                {
                    continue;
                }
                if (Op == spv::OpConstant && Size == 4)
                {
                    this->m_Literals[C[2]] = C[3];
                }
                if (Op == spv::OpDecorate && Size == 4 &&
                    C[2] == spv::DecorationFPRoundingMode)
                {
                    if (C[3] == spv::FPRoundingModeRTZ)
                    {
                        this->m_Truncate.insert(C[1]);
                    }
                    else if (C[3] != spv::FPRoundingModeRTE)
                    {
                        return false;
                    }
                }
                if (Op == spv::OpExecutionMode && Size == 4 && C[3] == 16)
                {
                    this->m_RoundToZero |=
                        C[2] == spv::ExecutionModeRoundingModeRTZ;
                }
                if (Op < spv::OpTypeVoid ||
                    Op > spv::OpTypePointer ||
                    Size < 2)
                {
                    continue;
                }
                this->m_Types[C[1]] = C;
                if (Op == spv::OpTypeBool)
                {
                    this->m_Boolean = C[1];
                }
                if (Op == spv::OpTypeInt && Size == 4 && C[2] == 32 && !C[3])
                {
                    this->m_Unsigned = C[1];
                }
                if ((Op == spv::OpTypeInt && Size == 4 && C[2] == 16) ||
                    (Op == spv::OpTypeFloat && Size == 3 && C[2] == 16))
                {
                    Narrow.insert(C[1]);
                    if (Op == spv::OpTypeFloat)
                    {
                        this->m_Half.insert(C[1]);
                    }
                }
                if ((Op == spv::OpTypeArray || Op == spv::OpTypeRuntimeArray ||
                    Op == spv::OpTypeMatrix || Op == spv::OpTypeVector) &&
                    Size >= 3 && Narrow.count(C[2]))
                {
                    Narrow.insert(C[1]);
                    if (Op == spv::OpTypeVector && this->m_Half.count(C[2]))
                    {
                        this->m_Half.insert(C[1]);
                    }
                }
                if (Op == spv::OpTypeStruct)
                {
                    for (uint32_t K = 2; K < Size; ++K)
                    {
                        if (Narrow.count(C[K]))
                        {
                            Narrow.insert(C[1]);
                            break;
                        }
                    }
                }
            }
            if (!First || Narrow.empty())
            {
                return First != 0;
            }
            spirv_cross::Compiler Layout(Input);
            auto& Globals = this->m_Globals;
            if (!this->m_Unsigned)
            {
                this->m_Unsigned = this->Id();
                Globals.insert(Globals.end(), { (4u << 16) | spv::OpTypeInt,
                    this->m_Unsigned, 32, 0 });
            }
            if (!this->m_Boolean)
            {
                this->m_Boolean = this->Id();
                Globals.insert(Globals.end(), { (2u << 16) | spv::OpTypeBool,
                    this->m_Boolean });
            }
            auto Array = this->Id();
            auto Block = this->Id();
            auto Pointer = this->Id();
            this->m_Pointer = this->Id();
            constexpr auto Storage = spv::StorageClassStorageBuffer;
            Globals.insert(Globals.end(), {
                (3u << 16) | spv::OpTypeRuntimeArray, Array, this->m_Unsigned,
                (3u << 16) | spv::OpTypeStruct, Block, Array,
                (4u << 16) | spv::OpTypePointer, Pointer, Storage, Block,
                (4u << 16) | spv::OpTypePointer, this->m_Pointer, Storage,
                this->m_Unsigned });
            auto& Code = this->m_Code;
            Code.assign(Input.begin(), Input.begin() + 5);
            bool Decorated = false;
            for (size_t I = 5; I < First; I += Input[I] >> 16)
            {
                auto C = Input.data() + I;
                auto Size = C[0] >> 16;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                if (!Decorated &&
                    Op >= spv::OpTypeVoid &&
                    Op <= spv::OpTypePointer)
                {
                    Code.insert(Code.end(), {
                        (4u << 16) | spv::OpDecorate, Array,
                        spv::DecorationArrayStride, 1,
                        (3u << 16) | spv::OpDecorate, Block,
                        spv::DecorationBlock,
                        (5u << 16) | spv::OpMemberDecorate, Block, 0,
                        spv::DecorationOffset, 0 });
                    Decorated = true;
                }
                if (Op == spv::OpVariable && Size == 4 &&
                    (C[3] == Storage || C[3] == spv::StorageClassUniform))
                {
                    auto Type = this->m_Types.at(C[1])[3];
                    auto Kind = this->m_Types.at(Type)[0] & 0xffff;
                    bool Buffer = C[3] == Storage || Layout.has_decoration(
                        Type,
                        spv::DecorationBufferBlock);
                    if (Narrow.count(Type) &&
                        Buffer &&
                        Kind == spv::OpTypeStruct)
                    {
                        auto& Target = this->m_Addresses[C[2]];
                        Target.Type = Type;
                        Target.Variable = C[2];
                        Target.Volatile = Layout.has_decoration(
                            C[2],
                            spv::DecorationVolatile);
                        Globals.insert(Globals.end(), {
                            (4u << 16) | spv::OpVariable, Pointer, C[2],
                            Storage });
                        continue;
                    }
                }
                if (Op == spv::OpTypeFloat && this->m_Half.count(C[1]))
                {
                    Code.insert(Code.end(), {
                        (4u << 16) | spv::OpTypeInt, C[1], 16, 0 });
                    continue;
                }
                if (Op != spv::OpDecorate || Size != 4 ||
                    C[2] != spv::DecorationFPRoundingMode)
                {
                    Code.insert(Code.end(), C, C + Size);
                }
            }
            if (this->m_Addresses.empty())
            {
                return true;
            }
            this->RawBlock = Block;
            auto Start = Code.size();
            for (size_t I = First; I < Input.size(); I += Input[I] >> 16)
            {
                auto C = Input.data() + I;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                if (!this->Access(Layout, C, Op, C[0] >> 16))
                {
                    return false;
                }
            }
            // Cross never declares a block as an HLSL value type. Only
            // whole-block transfers need the old type as a temporary. The
            // interface itself now uses the raw block, not this structure.
            if (!this->m_LocalBlocks.empty())
            {
                for (size_t I = 5; I < Start; I += Code[I] >> 16)
                {
                    auto C = Code.data() + I;
                    if (C[0] == ((3u << 16) | spv::OpDecorate) &&
                        this->m_LocalBlocks.count(C[1]) &&
                        (C[2] == spv::DecorationBlock ||
                            C[2] == spv::DecorationBufferBlock))
                    {
                        std::fill_n(C, 3, (1u << 16) | spv::OpNop);
                    }
                }
            }
            Code.insert(Code.begin() + Start, Globals.begin(), Globals.end());
            Code[3] = this->m_Next;
            Input.swap(Code);
            Trace("Storage16 scalar accesses=%u", this->m_Leaves);
            return true;
        }
    };
}
