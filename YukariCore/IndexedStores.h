/*
 * PROJECT:    Yukari
 * FILE:       IndexedStores.h
 * PURPOSE:    Address scalar fields in private arrays and matrices on SM4
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "ComputeStorage.h"
#include <unordered_map>

namespace Yukari
{
    // FXC cannot dynamically write a matrix component or an array embedded
    // in a structure (X3500 / X3550). Enumerate only small fixed composites
    // in invocation-private memory. Keep both indices and the RHS in SSA;
    // never turn a shared or external write into a read-modify-write.
    class IndexedStores
    {
    private:
        using Words = std::vector<uint32_t>;
        using Line = uint32_t const*;
        std::unordered_map<uint32_t, Line> m_Definitions;
        std::unordered_map<uint32_t, uint32_t> m_Constants;
        Words m_Globals;
        Words m_Body;
        uint32_t m_Next = 0;
        uint32_t m_Boolean = 0;
        uint32_t m_Count = 0;

        struct Axis
        {
            uint32_t Type = 0;
            uint32_t Index = 0;
            uint32_t Count = 0;
            bool Literal = false;
            bool OutOfRange = false;
        };

        Line Definition(uint32_t Id) const
        {
            auto It = this->m_Definitions.find(Id);
            return It == this->m_Definitions.end() ? nullptr : It->second;
        }

        bool Dimension(Line& Type, uint32_t Id, Axis& A) const
        {
            auto Index = this->Definition(Id);
            if (!Type || !Index || *Index >> 16 < 3)
            {
                return false;
            }
            auto Integer = this->Definition(Index[1]);
            if (!Integer || *Integer != ((4u << 16) | spv::OpTypeInt) ||
                Integer[2] != 32)
            {
                return false;
            }
            A.Type = Index[1];
            A.Index = Id;
            A.Literal = *Index == ((4u << 16) | spv::OpConstant);
            if ((*Type & 0xffff) == spv::OpTypeStruct)
            {
                if (!A.Literal || *Type >> 16 < 3 ||
                    Index[3] >= (*Type >> 16) - 2)
                {
                    return false;
                }
                Type = this->Definition(Type[2 + Index[3]]);
            }
            else if (*Type == ((4u << 16) | spv::OpTypeArray))
            {
                auto Length = this->Definition(Type[3]);
                if (!Length || *Length != ((4u << 16) | spv::OpConstant))
                {
                    return false;
                }
                A.Count = Length[3];
                Type = this->Definition(Type[2]);
            }
            else if (*Type == ((4u << 16) | spv::OpTypeMatrix) ||
                *Type == ((4u << 16) | spv::OpTypeVector))
            {
                A.Count = Type[3];
                Type = this->Definition(Type[2]);
            }
            else
            {
                return false;
            }
            if (A.Literal)
            {
                // Do not emit an out-of-range literal component for FXC.
                A.OutOfRange = A.Count && Index[3] >= A.Count;
                if (!A.OutOfRange)
                {
                    A.Count = 1;
                }
            }
            return A.Count && A.Count <= 16;
        }

        uint32_t Compare(Axis const& A, uint32_t N, uint32_t& Index)
        {
            if (A.Literal)
            {
                Index = A.Index;
                return 0;
            }
            auto& Constant = this->m_Constants[(A.Type << 4) | N];
            if (!Constant)
            {
                Constant = this->m_Next++;
                this->m_Globals.insert(this->m_Globals.end(), {
                    (4u << 16) | spv::OpConstant, A.Type, Constant, N });
            }
            Index = Constant;
            auto Id = this->m_Next++;
            this->m_Body.insert(this->m_Body.end(), {
                (5u << 16) | spv::OpIEqual, this->m_Boolean, Id, A.Index,
                Constant });
            return Id;
        }

        // FXC can demand full unrolling just to read an indexable local
        // from a loop with a runtime bound. Keep the loop and select among
        // the actual elements, evaluating the original index only once.
        bool LowerRead(
            Line Access,
            Line Start,
            Line Instruction,
            Line Type)
        {
            Axis A;
            if (!Type || *Type != ((4u << 16) | spv::OpTypeArray) ||
                !this->Dimension(Type, Access[4], A) || A.Literal ||
                A.Count < 2 || !Type ||
                (*Type != ((3u << 16) | spv::OpTypeFloat) &&
                    *Type != ((4u << 16) | spv::OpTypeInt)) ||
                Type[2] != 32 || Type[1] != Instruction[1])
            {
                return false;
            }
            auto& Body = this->m_Body;
            Body.insert(Body.end(), Start, Instruction);
            this->EnsureBoolean();
            uint32_t Value = 0;
            for (uint32_t I = 0; I < A.Count; ++I)
            {
                uint32_t Index;
                auto Test = this->Compare(A, I, Index);
                auto Address = this->m_Next++;
                auto Item = this->m_Next++;
                Body.insert(Body.end(), {
                    (5u << 16) | spv::OpAccessChain, Access[1], Address,
                    Access[3], Index,
                    (4u << 16) | spv::OpLoad, Type[1], Item, Address });
                if (!I)
                {
                    Value = Item;
                    continue;
                }
                auto Result = I + 1 == A.Count ? Instruction[2] :
                    this->m_Next++;
                Body.insert(Body.end(), {
                    (6u << 16) | spv::OpSelect, Type[1], Result,
                    Test, Item, Value });
                Value = Result;
            }
            ++this->m_Count;
            return true;
        }

        void EnsureBoolean()
        {
            if (!this->m_Boolean)
            {
                this->m_Boolean = this->m_Next++;
                this->m_Globals.insert(this->m_Globals.end(), {
                    (2u << 16) | spv::OpTypeBool, this->m_Boolean });
            }
        }

        bool LowerAccess(Line Access, Line Start, Line Instruction, bool Write)
        {
            auto Base = this->Definition(Access[3]);
            if (!Base || (*Base & 0xffff) != spv::OpVariable ||
                (*Base >> 16) < 4 || (Base[3] != spv::StorageClassFunction &&
                    Base[3] != spv::StorageClassPrivate))
            {
                return false;
            }
            auto Pointer = this->Definition(Base[1]);
            if (!Pointer || *Pointer != ((4u << 16) | spv::OpTypePointer))
            {
                return false;
            }
            auto Type = this->Definition(Pointer[3]);
            if (*Access >> 16 == 5)
            {
                return this->LowerRead(Access, Start, Instruction, Type);
            }
            Axis A;
            Axis B;
            if (!this->Dimension(Type, Access[4], A) ||
                !this->Dimension(Type, Access[5], B) || !Type ||
                A.Count * B.Count > 16 ||
                (*Type != ((3u << 16) | spv::OpTypeFloat) &&
                    *Type != ((4u << 16) | spv::OpTypeInt)) || Type[2] != 32)
            {
                return false;
            }
            // An invalid literal can occur on an untaken path (X3504).
            // No defined component can be addressed in that case.
            if (A.OutOfRange || B.OutOfRange)
            {
                this->m_Body.insert(this->m_Body.end(), Start, Instruction);
                if (!Write)
                {
                    this->m_Globals.insert(this->m_Globals.end(), {
                        (3u << 16) | spv::OpConstantNull, Type[1],
                        Instruction[2] });
                }
                ++this->m_Count;
                return true;
            }
            if (!Write || (A.Literal && B.Literal))
            {
                return false;
            }
            this->m_Body.insert(this->m_Body.end(), Start, Instruction);
            this->EnsureBoolean();
            for (uint32_t I = 0; I < A.Count; ++I)
            {
                uint32_t X;
                auto Left = this->Compare(A, I, X);
                for (uint32_t J = 0; J < B.Count; ++J)
                {
                    uint32_t Y;
                    auto Right = this->Compare(B, J, Y);
                    auto Test = Left ? Left : Right;
                    auto& Body = this->m_Body;
                    if (Left && Right)
                    {
                        Test = this->m_Next++;
                        Body.insert(Body.end(), {
                            (5u << 16) | spv::OpLogicalAnd, this->m_Boolean,
                            Test, Left, Right });
                    }
                    auto Address = this->m_Next++;
                    auto Old = this->m_Next++;
                    auto Selected = this->m_Next++;
                    Body.insert(Body.end(), {
                        (6u << 16) | spv::OpAccessChain, Access[1], Address,
                        Access[3], X, Y,
                        (4u << 16) | spv::OpLoad, Type[1], Old, Address,
                        (6u << 16) | spv::OpSelect, Type[1], Selected,
                        Test, Instruction[2], Old,
                        (3u << 16) | spv::OpStore, Address, Selected });
                }
            }
            ++this->m_Count;
            return true;
        }

    public:
        void Lower(
            Words& Source,
            bool ReadArrays)
        {
            size_t First = 0;
            size_t Start = 0;
            this->m_Next = Source[3];
            for (size_t I = 5; I < Source.size(); I += Source[I] >> 16)
            {
                auto C = Source.data() + I;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                auto N = C[0] >> 16;
                if ((Op == spv::OpDecorate && N >= 3 &&
                    C[2] == spv::DecorationVolatile) ||
                    (Op == spv::OpMemberDecorate && N >= 4 &&
                        C[3] == spv::DecorationVolatile))
                {
                    return;
                }
                bool Result;
                bool Typed;
                spv::HasResultAndType(Op, &Result, &Typed);
                if (Result && N >= (Typed ? 3u : 2u))
                {
                    this->m_Definitions[C[Typed ? 2 : 1]] = C;
                }
                if (Op == spv::OpTypeBool && N == 2)
                {
                    this->m_Boolean = C[1];
                }
                if (Op == spv::OpFunction && !First)
                {
                    First = Start = I;
                }
                bool Write = Op == spv::OpStore && N == 3;
                if (!First || (!Write && !(Op == spv::OpLoad && N == 4)) ||
                    this->m_Next > 0x3fffff - 128 || this->m_Count >= 128)
                {
                    continue;
                }
                auto Access = this->Definition(C[Write ? 1 : 3]);
                if (!Access || ((*Access & 0xffff) != spv::OpAccessChain &&
                    (*Access & 0xffff) != spv::OpInBoundsAccessChain) ||
                    (*Access >> 16 != 6 &&
                        (Write || !ReadArrays || *Access >> 16 != 5)))
                {
                    continue;
                }
                if (this->LowerAccess(Access, Source.data() + Start, C, Write))
                {
                    Start = I + N;
                }
            }
            if (this->m_Count)
            {
                auto& Code = this->m_Globals;
                Code.insert(Code.begin(), Source.begin(),
                    Source.begin() + First);
                Code.insert(Code.end(), this->m_Body.begin(),
                    this->m_Body.end());
                Code.insert(Code.end(), Source.begin() + Start, Source.end());
                Code[3] = this->m_Next;
                Source.swap(Code);
                Trace("SM4 indexed private accesses=%u", this->m_Count);
            }
        }
    };
}
