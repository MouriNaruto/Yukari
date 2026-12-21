/*
 * PROJECT:    Yukari
 * FILE:       WorkgroupMemory.h
 * PURPOSE:    Typed workgroup addresses in a private SM4 register file
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "ComputeStorage.h"
#include <GLSL.std.450.h>

namespace Yukari::GroupPhases
{
    // SM4 allocates an entire indexable register for each array element,
    // even for scalar arrays. Address the four words of a register explicitly
    // so 4096 scalar words need only 1024 registers. Only a single physical
    // invocation can own this register file. Do not use it for native TGSM.
    class WorkgroupMemory
    {
    private:
        static constexpr uint32_t Capacity = SharedBytes / sizeof(uint32_t);
        static_assert(Capacity == 8192 && !(Capacity & (Capacity - 1)));
        using Words = std::vector<uint32_t>;
        using Type = spirv_cross::SPIRType;

        struct Address
        {
            uint32_t Pointee = 0;
            uint32_t Fixed = 0;
            uint32_t Dynamic = 0;
        };

        struct Layout
        {
            uint32_t Words = 0;
            uint32_t Count = 0;
            uint32_t Element = 0;
            uint32_t Registers = 0;
        };

        spirv_cross::CompilerHLSL& Compiler;
        std::vector<Layout> Types;
        std::vector<Address> Addresses;
        Words ValueTypes;
        Words Literals;
        Words Constants;
        Words Globals;
        Words Code;
        uint32_t Next = 0;
        uint32_t Unsigned = 0;
        uint32_t Boolean = 0;
        uint32_t Pointer = 0;
        uint32_t Vector = 0;
        uint32_t Arena = 0;
        uint32_t Used = 0;
        uint32_t Registers = 0;
        uint32_t Standard = 0;
        uint32_t Float = 0;
        uint32_t Pair = 0;
        uint32_t Wide = 0;
        bool HalfPairs = false;
        bool NativeWords = false;
        uint32_t BankWords = Capacity;

        uint32_t Id()
        {
            if (this->Next >= 0x3fffff || this->Code.size() > (1u << 24))
            {
                throw std::length_error("Workgroup expansion limit");
            }
            return this->Next++;
        }

        uint32_t Constant(uint32_t Value)
        {
            uint32_t& Result = this->Constants.at(Value);
            if (!Result)
            {
                Result = this->Id();
                this->Globals.insert(this->Globals.end(), {
                    (4u << 16) | spv::OpConstant, this->Unsigned, Result,
                    Value });
            }
            return Result;
        }

        void Emit(spv::Op Op, std::initializer_list<uint32_t> Args)
        {
            this->Code.push_back((static_cast<uint32_t>(Args.size() + 1)
                << 16) | Op);
            this->Code.insert(this->Code.end(), Args);
        }

        uint32_t Binary(spv::Op Op, uint32_t Left, uint32_t Right)
        {
            auto Result = this->Id();
            this->Emit(Op, { this->Unsigned, Result, Left, Right });
            return Result;
        }

        // Ordinary Workgroup objects have no host-visible layout. The
        // same recursive word layout is used for indexing and composite
        // loads/stores. Specialize array bounds before assigning bases.
        uint32_t Size(uint32_t Index, uint32_t Depth = 0)
        {
            if (Depth > 64)
            {
                return 0;
            }
            auto& L = this->Types.at(Index);
            if (L.Words)
            {
                return L.Words;
            }
            auto const& T = this->Compiler.get_type(Index);
            if (T.pointer)
            {
                return 0;
            }
            if (T.array.empty() && T.columns == 1 && T.vecsize == 2 &&
                T.basetype == Type::Half)
            {
                // A pair is an indivisible leaf. Offset rejects pointers
                // to either component rather than widening their writes.
                this->HalfPairs = true;
                L.Words = L.Registers = 1;
            }
            else if (!T.array.empty() || T.columns > 1 || T.vecsize > 1)
            {
                if (!T.array.empty())
                {
                    auto N = T.array.back();
                    L.Count = T.array_size_literal.back() ? N :
                        this->Compiler.evaluate_constant_u32(N);
                }
                else
                {
                    L.Count = T.columns > 1 ? T.columns : T.vecsize;
                }
                L.Element = T.parent_type;
                auto Width = this->Size(L.Element, Depth + 1);
                if (!Width || !L.Count || L.Count > Capacity / Width)
                {
                    return 0;
                }
                L.Words = Width * L.Count;
                L.Registers = T.array.empty() ? T.columns :
                    this->Types.at(L.Element).Registers * L.Count;
            }
            else if (T.basetype == Type::Struct)
            {
                L.Count = static_cast<uint32_t>(T.member_types.size());
                for (auto Member : T.member_types)
                {
                    auto Width = this->Size(Member, Depth + 1);
                    if (!Width || Width > Capacity - L.Words)
                    {
                        return 0;
                    }
                    L.Words += Width;
                    L.Registers += this->Types.at(Member).Registers;
                }
            }
            else if (T.basetype == Type::Boolean || (T.width == 32 &&
                (T.basetype == Type::Int || T.basetype == Type::UInt ||
                    T.basetype == Type::Float)))
            {
                L.Words = 1;
                L.Registers = 1;
            }
            return L.Words;
        }

        // Alignment and cache hints have no observable effect on a private
        // register access. Never interpret a literal alignment as an ID.
        static bool PlainAccess(uint32_t const* C, uint32_t Required)
        {
            auto Length = C[0] >> 16;
            if (Length <= Required)
            {
                return Length == Required;
            }
            auto Flags = C[Required];
            constexpr uint32_t Aligned = spv::MemoryAccessAlignedMask;
            constexpr uint32_t Hints = Aligned |
                spv::MemoryAccessNontemporalMask;
            return !(Flags & ~Hints) &&
                Length == Required + ((Flags & Aligned) ? 2u : 1u);
        }

        bool Offset(Address& Location, uint32_t Index)
        {
            auto const& L = this->Types.at(Location.Pointee);
            auto Value = this->Literals.at(Index);
            if (!L.Element)
            {
                if (Value >= L.Count)
                {
                    return false;
                }
                auto const& Members = this->Compiler.get_type(
                    Location.Pointee).member_types;
                for (uint32_t N = 0; N < Value; ++N)
                {
                    Location.Fixed += this->Types.at(Members[N]).Words;
                }
                Location.Pointee = Members[Value];
                return true;
            }
            Location.Pointee = L.Element;
            auto Stride = this->Types.at(L.Element).Words;
            if (Value < L.Count)
            {
                Location.Fixed += Value * Stride;
                return true;
            }
            auto Id = this->ValueTypes.at(Index);
            if (Id != this->Unsigned)
            {
                auto const& T = this->Compiler.get_type(Id);
                if ((T.basetype != Type::Int && T.basetype != Type::UInt) ||
                    T.width != 32)
                {
                    return false;
                }
                auto Result = this->Id();
                this->Emit(spv::OpBitcast, { this->Unsigned, Result, Index });
                Index = Result;
            }
            if (Stride > 1)
            {
                Index = this->Binary(spv::OpIMul, Index,
                    this->Constant(Stride));
            }
            Location.Dynamic = Location.Dynamic ? this->Binary(spv::OpIAdd,
                Location.Dynamic, Index) : Index;
            return true;
        }

        uint32_t Word(Address const& Location, uint32_t& Column)
        {
            auto Row = this->Constant(Location.Fixed >> 2);
            Column = this->Constant(Location.Fixed & 3);
            if (Location.Dynamic)
            {
                auto Offset = Location.Dynamic;
                if (Location.Fixed)
                {
                    Offset = this->Binary(spv::OpIAdd, Offset,
                        this->Constant(Location.Fixed));
                }
                // A valid index is unchanged. An out-of-bounds invocation
                // must never index a register outside the physical bank.
                bool Mask = !(this->BankWords & (this->BankWords - 1));
                Offset = this->Binary(Mask ? spv::OpBitwiseAnd : spv::OpUMod,
                    Offset, this->Constant(this->BankWords - Mask));
                Row = this->Binary(spv::OpShiftRightLogical, Offset,
                    this->Constant(2));
                Column = this->Binary(spv::OpBitwiseAnd, Offset,
                    this->Constant(3));
            }
            auto Result = this->Id();
            this->Emit(spv::OpAccessChain, { this->Pointer, Result,
                this->Arena, Row });
            return Result;
        }

        uint32_t Convert(uint32_t Target, uint32_t Value)
        {
            auto Id = this->Id();
            this->Emit(spv::OpFConvert, { Target, Id, Value });
            return Id;
        }

        uint32_t PackPair(uint32_t Value)
        {
            auto Id = this->Id();
            this->Emit(spv::OpExtInst, { this->Unsigned, Id, this->Standard,
                GLSLstd450PackHalf2x16, Value });
            return Id;
        }

        uint32_t UnpackPair(uint32_t Bits)
        {
            auto Id = this->Id();
            this->Emit(spv::OpExtInst, { this->Pair, Id, this->Standard,
                GLSLstd450UnpackHalf2x16, Bits });
            return Id;
        }

        // Quantize at the defining instruction. The widened registers may
        // carry a rounded value but may not defer rounding to a later store.
        bool Round(uint32_t const* C, bool Dot)
        {
            auto Input = this->ValueTypes.at(C[3]);
            auto Width = this->Compiler.get_type(C[1]).vecsize;
            uint32_t Value = C[3];
            if (Dot)
            {
                auto const& Operand = this->Compiler.get_type(Input);
                if (Width != 1 || Operand.basetype != Type::Half ||
                    (Operand.vecsize != 2 && Operand.vecsize != 4) ||
                    this->ValueTypes.at(C[4]) != Input)
                {
                    return false;
                }
                auto Target = Operand.vecsize == 2 ? this->Pair : this->Wide;
                if (!Target)
                {
                    return false;
                }
                auto Left = this->Convert(Target, C[3]);
                auto Right = this->Convert(Target, C[4]);
                Value = this->Id();
                this->Emit(spv::OpDot, { this->Float, Value, Left, Right });
            }
            else if ((Width != 1 || Input != this->Float) &&
                (Width != 2 || Input != this->Pair))
            {
                return false;
            }
            if (Width == 1)
            {
                auto Splat = this->Id();
                this->Emit(spv::OpCompositeConstruct,
                    { this->Pair, Splat, Value, Value });
                Value = Splat;
            }
            Value = this->UnpackPair(this->PackPair(Value));
            if (Width == 1)
            {
                auto Scalar = this->Id();
                this->Emit(spv::OpCompositeExtract,
                    { this->Float, Scalar, Value, 0 });
                Value = Scalar;
            }
            this->Emit(spv::OpFConvert, { C[1], C[2], Value });
            return true;
        }

        void Transfer(Address Location, uint32_t Value, bool Load)
        {
            auto Index = Location.Pointee;
            auto const& L = this->Types.at(Index);
            auto const& T = this->Compiler.get_type(Index);
            if (!L.Count && T.basetype == Type::Half)
            {
                Location.Pointee = this->Unsigned;
                if (Load)
                {
                    auto Bits = this->Id();
                    this->Transfer(Location, Bits, true);
                    this->Emit(spv::OpFConvert,
                        { Index, Value, this->UnpackPair(Bits) });
                }
                else
                {
                    auto Data = this->Convert(this->Pair, Value);
                    this->Transfer(Location, this->PackPair(Data), false);
                }
                return;
            }
            if (L.Count)
            {
                Words Elements;
                for (uint32_t N = 0; N < L.Count; ++N)
                {
                    Location.Pointee = L.Element ? L.Element :
                        static_cast<uint32_t>(T.member_types[N]);
                    uint32_t Item = this->Id();
                    if (Load)
                    {
                        Elements.push_back(Item);
                    }
                    else
                    {
                        this->Emit(spv::OpCompositeExtract,
                            { Location.Pointee, Item, Value, N });
                    }
                    this->Transfer(Location, Item, Load);
                    Location.Fixed += this->Types.at(Location.Pointee).Words;
                }
                if (Load)
                {
                    this->Code.insert(this->Code.end(), {
                        ((L.Count + 3) << 16) | spv::OpCompositeConstruct,
                        Index, Value });
                    this->Code.insert(this->Code.end(), Elements.begin(),
                        Elements.end());
                }
                return;
            }
            if (this->NativeWords)
            {
                // A singleton has no cross-lane write conflicts. Use real
                // scalar TGSM addresses, not a four-word read/modify/write.
                // Read with workgroup-scope InterlockedAdd(0) so FXC cannot
                // forward a prior constant store across the memory fence.
                auto Offset = this->Constant(Location.Fixed);
                if (Location.Dynamic)
                {
                    Offset = this->Binary(spv::OpIAdd, Offset,
                        Location.Dynamic);
                    Offset = this->Binary(spv::OpUMod, Offset,
                        this->Constant(this->Used));
                }
                auto Target = this->Id();
                this->Emit(spv::OpAccessChain, { this->Pointer, Target,
                    this->Arena, Offset });
                auto Bits = Index == this->Unsigned ? Value : this->Id();
                if (Load)
                {
                    this->Emit(spv::OpAtomicLoad, { this->Unsigned, Bits,
                        Target, this->Constant(spv::ScopeWorkgroup),
                        this->Constant(0) });
                    if (T.basetype == Type::Boolean)
                    {
                        this->Emit(spv::OpINotEqual, { Index, Value, Bits,
                            this->Constant(0) });
                    }
                    else if (Bits != Value)
                    {
                        this->Emit(spv::OpBitcast, { Index, Value, Bits });
                    }
                }
                else
                {
                    if (T.basetype == Type::Boolean)
                    {
                        this->Emit(spv::OpSelect, { this->Unsigned, Bits,
                            Value, this->Constant(1), this->Constant(0) });
                    }
                    else if (Bits != Value)
                    {
                        this->Emit(spv::OpBitcast,
                            { this->Unsigned, Bits, Value });
                    }
                    this->Emit(spv::OpStore, { Target, Bits });
                }
                return;
            }
            // A dynamically indexed component of an indexed l-value would
            // force FXC to unroll the lane loop. Read and replace the whole
            // register, preserving the three neighbouring words.
            uint32_t Column;
            auto Target = this->Word(Location, Column);
            auto Row = this->Id();
            this->Emit(spv::OpLoad, { this->Vector, Row, Target });
            uint32_t Parts[4];
            uint32_t Match[4];
            for (uint32_t I = 0; I < 4; ++I)
            {
                Parts[I] = this->Id();
                this->Emit(spv::OpCompositeExtract, { this->Unsigned,
                    Parts[I], Row, I });
                Match[I] = this->Id();
                this->Emit(spv::OpIEqual, { this->Boolean, Match[I],
                    Column, this->Constant(I) });
            }
            if (Load)
            {
                uint32_t Bits = Parts[0];
                for (uint32_t I = 1; I < 4; ++I)
                {
                    auto Select = Index == this->Unsigned && I == 3 ?
                        Value : this->Id();
                    this->Emit(spv::OpSelect, { this->Unsigned, Select,
                        Match[I], Parts[I], Bits });
                    Bits = Select;
                }
                if (T.basetype == Type::Boolean)
                {
                    this->Emit(spv::OpINotEqual, { Index, Value, Bits,
                        this->Constant(0) });
                }
                else if (Bits != Value)
                {
                    this->Emit(spv::OpBitcast, { Index, Value, Bits });
                }
            }
            else
            {
                auto Bits = Index == this->Unsigned ? Value : this->Id();
                if (T.basetype == Type::Boolean)
                {
                    this->Emit(spv::OpSelect, { this->Unsigned, Bits, Value,
                        this->Constant(1), this->Constant(0) });
                }
                else if (Bits != Value)
                {
                    this->Emit(spv::OpBitcast,
                        { this->Unsigned, Bits, Value });
                }
                for (uint32_t I = 0; I < 4; ++I)
                {
                    auto Select = this->Id();
                    this->Emit(spv::OpSelect, { this->Unsigned, Select,
                        Match[I], Bits, Parts[I] });
                    Parts[I] = Select;
                }
                uint32_t Updated = this->Id();
                this->Emit(spv::OpCompositeConstruct, { this->Vector, Updated,
                    Parts[0], Parts[1], Parts[2], Parts[3] });
                this->Emit(spv::OpStore, { Target, Updated });
            }
        }

    public:
        explicit WorkgroupMemory(spirv_cross::CompilerHLSL& Shader) :
            Compiler(Shader)
        {
        }

        bool Pack(Words& Source, bool KeepSmall, bool& Packed,
            VkPipeline_T& Pipeline, bool Parallel, bool Native = false)
        {
            this->NativeWords = Native;
            this->Next = Source[3];
            this->Types.resize(this->Next);
            this->Addresses.resize(this->Next);
            this->Literals.resize(this->Next, UINT32_MAX);
            this->ValueTypes.resize(this->Next);
            this->Constants.resize(Capacity + 1);
            size_t First = 0;
            bool UnsupportedMode = false;
            for (size_t I = 5; I < Source.size(); I += Source[I] >> 16)
            {
                auto C = Source.data() + I;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                auto Length = C[0] >> 16;
                if (Op == spv::OpFunction && !First)
                {
                    First = I;
                }
                if (Op == spv::OpExecutionMode && Length == 4 && C[3] == 16)
                {
                    UnsupportedMode |=
                        C[2] == spv::ExecutionModeRoundingModeRTZ ||
                        C[2] == spv::ExecutionModeDenormFlushToZero;
                }
                if (Op == spv::OpDecorate && Length == 4 &&
                    C[2] == spv::DecorationFPRoundingMode)
                {
                    UnsupportedMode |= C[3] != spv::FPRoundingModeRTE;
                }
                if (Op == spv::OpExtInstImport && Length == 6 &&
                    !::memcmp(C + 2, "GLSL.std.450", sizeof("GLSL.std.450")))
                {
                    this->Standard = C[1];
                }
                if (Op == spv::OpTypeFloat && Length == 3 && C[2] == 32)
                {
                    this->Float = C[1];
                }
                if (Op == spv::OpTypeVector && Length == 4 &&
                    C[2] == this->Float)
                {
                    if (C[3] == 2)
                    {
                        this->Pair = C[1];
                    }
                    if (C[3] == 4)
                    {
                        this->Wide = C[1];
                    }
                }
                if (Op == spv::OpTypeBool && Length == 2)
                {
                    this->Boolean = C[1];
                }
                if (!this->Unsigned && Op == spv::OpTypeInt &&
                    Length == 4 && C[2] == 32 && !C[3])
                {
                    this->Unsigned = C[1];
                }
                if (Op == spv::OpTypeVector && Length == 4 &&
                    C[2] == this->Unsigned && C[3] == 4)
                {
                    this->Vector = C[1];
                }
                if (Op == spv::OpTypePointer && Length == 4 &&
                    C[2] == spv::StorageClassWorkgroup && C[3] == this->Vector)
                {
                    this->Pointer = C[1];
                }
                if (Op == spv::OpConstant && Length == 4)
                {
                    this->Literals.at(C[2]) = C[3];
                }
                if (Op == spv::OpVariable && Length >= 4 &&
                    C[3] == spv::StorageClassWorkgroup)
                {
                    auto Element = this->Compiler.get_type(C[1]).parent_type;
                    uint32_t Width = this->Size(Element);
                    if (Length != 4 || !Width || Width > Capacity - this->Used)
                    {
                        return false;
                    }
                    // Grow down from the end of the private register bank.
                    // Even a partial final row ends at component w; ordinary
                    // dynamic indexing has the same upper bound at any size.
                    this->Used += Width;
                    this->Registers += this->Types.at(Element).Registers;
                    this->Addresses.at(C[2]) = { Element,
                        Capacity - this->Used, 0 };
                }
                bool Result;
                bool Typed;
                spv::HasResultAndType(Op, &Result, &Typed);
                if (Typed && Length >= 3)
                {
                    this->ValueTypes.at(C[2]) = C[1];
                }
            }
            if (!First || !this->Used)
            {
                return false;
            }
            if (Native)
            {
                if (this->HalfPairs)
                {
                    return true;
                }
                this->BankWords = this->Used;
                this->Pointer = 0;
            }
            else
            {
                Trace("SM4 shared allocation bytes=%u capacity=%u",
                    this->Used * 4, SharedBytes);
            }
            if (this->HalfPairs)
            {
                if (!this->Pair || !this->Standard || !this->Unsigned ||
                    UnsupportedMode)
                {
                    return false;
                }
                Trace("SM4 binary16 shared pairs");
            }
            else if (Parallel && this->Used > 4096)
            {
                // Keep separate scalar objects for the parallel pass
                // scheduler. Its snapshot is word addressed, not an SM4
                // indexable temporary with a four-component write mask.
                Pipeline.CheckpointWords = this->Used;
                return true;
            }
            else if (!Native && (this->Used <= 1 ||
                (KeepSmall && this->Registers <= 1024)))
            {
                return true;
            }
            // Leave room for private state. Use the original 1024-row bank
            // for ordinary layouts, compact pairs and grow large layouts.
            auto Minimum = this->HalfPairs ? 4u : 4096u;
            while (this->BankWords > Minimum &&
                this->BankWords / 2 >= this->Used)
            {
                this->BankWords /= 2;
            }
            if (!Native && this->Used > 4096)
            {
                this->BankWords = (this->Used + 3u) & ~3u;
            }
            for (auto& Base : this->Addresses)
            {
                if (Base.Pointee)
                {
                    Base.Fixed -= Capacity - this->BankWords;
                }
            }
            Pipeline.HalfPairs = this->HalfPairs;
            Pipeline.SharedRows = Native ? 0 : this->BankWords / 4;
            if (!this->Boolean)
            {
                this->Boolean = this->Id();
                this->Globals.insert(this->Globals.end(), {
                    (2u << 16) | spv::OpTypeBool, this->Boolean });
            }
            if (!this->Unsigned)
            {
                this->Unsigned = this->Id();
                this->Globals.insert(this->Globals.end(), {
                    (4u << 16) | spv::OpTypeInt, this->Unsigned, 32, 0 });
            }
            if (!this->Vector)
            {
                this->Vector = this->Id();
                this->Globals.insert(this->Globals.end(), {
                    (4u << 16) | spv::OpTypeVector, this->Vector,
                    this->Unsigned, 4 });
            }
            constexpr uint32_t Shared = spv::StorageClassWorkgroup;
            auto Unit = Native ? this->Unsigned : this->Vector;
            if (!this->Pointer)
            {
                this->Pointer = this->Id();
                this->Globals.insert(this->Globals.end(), {
                    (4u << 16) | spv::OpTypePointer, this->Pointer, Shared,
                    Unit });
            }
            auto Rows = this->Constant(Native ? this->Used :
                this->BankWords / 4);
            auto Array = this->Id();
            auto Base = this->Id();
            this->Arena = this->Id();
            this->Globals.insert(this->Globals.end(), {
                (4u << 16) | spv::OpTypeArray, Array, Unit, Rows,
                (4u << 16) | spv::OpTypePointer, Base, Shared, Array,
                (4u << 16) | spv::OpVariable, Base, this->Arena, Shared });
            for (size_t I = First; I < Source.size(); I += Source[I] >> 16)
            {
                auto C = Source.data() + I;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                auto Length = C[0] >> 16;
                bool Result;
                bool Typed;
                spv::HasResultAndType(Op, &Result, &Typed);
                if (this->HalfPairs && Typed && Length >= 3 &&
                    this->Compiler.get_type(C[1]).basetype == Type::Half &&
                    !this->Compiler.get_type(C[1]).pointer)
                {
                    if ((Op == spv::OpFConvert && Length == 4) ||
                        (Op == spv::OpDot && Length == 5))
                    {
                        if (!this->Round(C, Op == spv::OpDot))
                        {
                            return false;
                        }
                        continue;
                    }
                    if (Op != spv::OpLoad && Op != spv::OpCompositeExtract &&
                        Op != spv::OpCompositeConstruct &&
                        Op != spv::OpCopyObject &&
                        Op != spv::OpFunctionParameter)
                    {
                        return false;
                    }
                }
                if ((Op == spv::OpAccessChain ||
                    Op == spv::OpInBoundsAccessChain ||
                    Op == spv::OpCopyObject) && Length >= 4 &&
                    this->Addresses.at(C[3]).Pointee)
                {
                    auto Location = this->Addresses.at(C[3]);
                    for (uint32_t K = 4; K < Length; ++K)
                    {
                        if (!this->Offset(Location, C[K]))
                        {
                            return false;
                        }
                    }
                    auto const& Target = this->Compiler.get_type(C[1]);
                    if (!Target.pointer ||
                        Target.parent_type != Location.Pointee)
                    {
                        return false;
                    }
                    this->Addresses.at(C[2]) = Location;
                }
                else if (Op == spv::OpLoad && Length >= 4 &&
                    this->Addresses.at(C[3]).Pointee)
                {
                    if (!PlainAccess(C, 4) ||
                        this->Addresses.at(C[3]).Pointee != C[1])
                    {
                        return false;
                    }
                    this->Transfer(this->Addresses.at(C[3]), C[2], true);
                }
                else if (Op == spv::OpStore && Length >= 3 &&
                    this->Addresses.at(C[1]).Pointee)
                {
                    if (!PlainAccess(C, 3) || this->ValueTypes.at(C[2]) !=
                        this->Addresses.at(C[1]).Pointee)
                    {
                        return false;
                    }
                    this->Transfer(this->Addresses.at(C[1]), C[2], false);
                }
                else if ((Op == spv::OpCopyMemory ||
                    Op == spv::OpCopyMemorySized) && Length >= 3 &&
                    (this->Addresses.at(C[1]).Pointee ||
                        this->Addresses.at(C[2]).Pointee))
                {
                    // Materialize the source value before touching the
                    // destination. Leave non-Workgroup access to Cross.
                    auto To = this->Addresses.at(C[1]);
                    auto From = this->Addresses.at(C[2]);
                    if (!PlainAccess(C, 3) || Op != spv::OpCopyMemory ||
                        (To.Pointee && From.Pointee &&
                            To.Pointee != From.Pointee))
                    {
                        return false;
                    }
                    auto Value = this->Id();
                    if (From.Pointee)
                    {
                        this->Transfer(From, Value, true);
                    }
                    else
                    {
                        this->Emit(spv::OpLoad, { To.Pointee, Value, C[2] });
                    }
                    if (To.Pointee)
                    {
                        this->Transfer(To, Value, false);
                    }
                    else
                    {
                        this->Emit(spv::OpStore, { C[1], Value });
                    }
                }
                else
                {
                    // Passing a removed address to an unexpanded helper
                    // would leave a dangling SPIR-V reference.
                    if (Op == spv::OpFunctionCall)
                    {
                        for (uint32_t K = 4; K < Length; ++K)
                        {
                            if (this->Addresses.at(C[K]).Pointee)
                            {
                                return false;
                            }
                        }
                    }
                    this->Code.insert(this->Code.end(), C, C + Length);
                }
            }
            Words Output(Source.begin(), Source.begin() + 5);
            for (size_t I = 5; I < First; I += Source[I] >> 16)
            {
                auto C = Source.data() + I;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                auto Length = C[0] >> 16;
                if ((Op == spv::OpVariable && Length >= 4 && C[3] == Shared) ||
                    ((Op == spv::OpName || Op == spv::OpDecorate) &&
                        Length >= 2 && this->Addresses.at(C[1]).Pointee))
                {
                    continue;
                }
                Output.insert(Output.end(), C, C + Length);
            }
            Output[3] = this->Next;
            Output.insert(Output.end(), this->Globals.begin(),
                this->Globals.end());
            Output.insert(Output.end(), this->Code.begin(), this->Code.end());
            Source.swap(Output);
            if (Native)
            {
                Trace("SM5 shared word layout bytes=%u", this->Used * 4);
                return true;
            }
            Packed = true;
            Trace("SM4 shared registers=%u words=%u base=%u",
                this->BankWords / 4, this->Used, this->BankWords - this->Used);
            return true;
        }
    };
}
