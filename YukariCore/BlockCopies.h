/*
 * PROJECT:    Yukari
 * FILE:       BlockCopies.h
 * PURPOSE:    SPIR-V composite copies at raw storage-buffer boundaries
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "ComputeStorage.h"
#include <algorithm>
#include <unordered_map>

namespace Yukari
{
    // A whole block is not an assignable HLSL resource. Walk the actual
    // member types instead. An empty structure contributes no stores and
    // member offsets, strides and padding stay under Cross layout control.
    class BlockCopies
    {
        using Words = std::vector<uint32_t>;
        using Map = std::unordered_map<uint32_t, uint32_t>;
        struct Pointer
        {
            uint32_t Type;
            uint32_t Storage;
            uint32_t Base;
            bool Root = false;
        };

        bool Aggregate(Pointer const& P) const
        {
            return (P.Storage == spv::StorageClassStorageBuffer ||
                P.Storage == spv::StorageClassUniform) && (P.Root ||
                (this->Types.at(P.Type)[0] & 0xffff) == spv::OpTypeArray);
        }

        uint32_t Next = 0;
        uint32_t Unsigned = 0;
        uint32_t Leaves = 0;
        uint32_t Nodes = 0;
        Map Literals;
        Map Indices;
        std::unordered_map<uint32_t, uint32_t const*> Types;
        std::unordered_map<uint32_t, Pointer> Pointers;
        std::unordered_map<uint64_t, uint32_t> PointerTypes;
        Words Declarations;
        Words Code;
        Words Path;
        Words Writes;

        static uint64_t Key(uint32_t Storage, uint32_t Type)
        {
            return (uint64_t(Storage) << 32) | Type;
        }

        uint32_t Access(Pointer const& Root, uint32_t Type)
        {
            auto& Target = this->PointerTypes[Key(Root.Storage, Type)];
            if (!Target)
            {
                Target = this->Next++;
                this->Declarations.insert(this->Declarations.end(), {
                    (4u << 16) | spv::OpTypePointer, Target, Root.Storage,
                    Type });
            }
            auto Value = this->Next++;
            uint32_t Count = 4 + static_cast<uint32_t>(this->Path.size());
            this->Code.insert(this->Code.end(), {
                (Count << 16) | spv::OpAccessChain, Target, Value, Root.Base });
            for (auto N : this->Path)
            {
                auto& Index = this->Indices[N];
                if (!Index)
                {
                    Index = this->Next++;
                    this->Declarations.insert(this->Declarations.end(), {
                        (4u << 16) | spv::OpConstant, this->Unsigned,
                        Index, N });
                }
                this->Code.push_back(Index);
            }
            return Value;
        }

        bool Copy(Pointer const& To, Pointer const& From, uint32_t Type)
        {
            // Empty members still cost traversal. Limit nodes as well as
            // emitted values for nested arrays of empty structures.
            if (this->Path.size() > 32 || this->Next > 0x3fffff - 40 ||
                ++this->Nodes > 65536)
            {
                return false;
            }
            if (this->Types.count(Type))
            {
                auto T = this->Types.at(Type);
                bool Array = (T[0] & 0xffff) == spv::OpTypeArray;
                uint32_t Count = (T[0] >> 16) - 2;
                if (Array)
                {
                    Count = this->Literals.at(T[3]);
                    if (!Count || Count > 4096)
                    {
                        return false;
                    }
                }
                for (uint32_t I = 0; I < Count; ++I)
                {
                    this->Path.push_back(I);
                    if (!this->Copy(To, From, T[Array ? 2 : I + 2]))
                    {
                        return false;
                    }
                    this->Path.pop_back();
                }
                return true;
            }
            if (++this->Leaves > 4096)
            {
                return false;
            }
            auto Value = this->Next++;
            if (From.Type)
            {
                auto Address = this->Access(From, Type);
                this->Code.insert(this->Code.end(), {
                    (4u << 16) | spv::OpLoad, Type, Value, Address });
            }
            else
            {
                uint32_t Size = 4 + static_cast<uint32_t>(this->Path.size());
                this->Code.insert(this->Code.end(), { (Size << 16) |
                    spv::OpCompositeExtract, Type, Value, From.Base });
                this->Code.insert(this->Code.end(), this->Path.begin(),
                    this->Path.end());
            }
            auto Target = this->Access(To, Type);
            this->Writes.insert(this->Writes.end(), {
                (3u << 16) | spv::OpStore, Target, Value });
            return true;
        }

    public:
        bool Lower(Words& Input)
        {
            size_t First = 0;
            bool Required = false;
            this->Next = Input[3];
            for (size_t N = 5; N < Input.size(); N += Input[N] >> 16)
            {
                auto C = Input.data() + N;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                auto Size = C[0] >> 16;
                if (Op == spv::OpFunction && !First)
                {
                    First = N;
                }
                if (Op == spv::OpTypeInt && Size == 4 && C[2] == 32 && !C[3])
                {
                    this->Unsigned = C[1];
                }
                if (Op == spv::OpConstant && Size == 4)
                {
                    this->Literals[C[2]] = C[3];
                }
                if ((Op == spv::OpTypeArray && Size == 4) ||
                    (Op == spv::OpTypeStruct && Size >= 2))
                {
                    this->Types[C[1]] = C;
                }
                if (Op == spv::OpTypePointer && Size == 4)
                {
                    this->PointerTypes[Key(C[2], C[3])] = C[1];
                    if (this->Types.count(C[3]))
                    {
                        this->Pointers[C[1]] = { C[3], C[2], 0 };
                    }
                }
                if ((Op == spv::OpVariable || Op == spv::OpAccessChain ||
                    Op == spv::OpInBoundsAccessChain || Op == spv::OpCopyObject)
                    && Size >= 4 && this->Pointers.count(C[1]))
                {
                    auto P = this->Pointers.at(C[1]);
                    if (Op == spv::OpCopyObject)
                    {
                        if (!this->Pointers.count(C[3]))
                        {
                            continue;
                        }
                        P = this->Pointers.at(C[3]);
                    }
                    else
                    {
                        P.Base = C[2];
                        P.Root = Op == spv::OpVariable;
                    }
                    this->Pointers[C[2]] = P;
                }
                if ((Op == spv::OpStore || Op == spv::OpCopyMemory) &&
                    Size == 3 && this->Pointers.count(C[1]))
                {
                    auto const& P = this->Pointers.at(C[1]);
                    Required |= this->Aggregate(P);
                }
            }
            if (!First || !Required)
            {
                return true;
            }
            if (!this->Unsigned)
            {
                this->Unsigned = this->Next++;
                this->Declarations.insert(this->Declarations.end(), {
                    (4u << 16) | spv::OpTypeInt, this->Unsigned, 32, 0 });
            }
            uint32_t Previous = 0;
            for (size_t N = First; N < Input.size();)
            {
                auto C = Input.data() + N;
                uint32_t Last = Previous;
                Previous = C[0];
                auto Size = C[0] >> 16;
                N += Size;
                if ((C[0] == ((3u << 16) | spv::OpStore) ||
                    C[0] == ((3u << 16) | spv::OpCopyMemory)) &&
                    this->Pointers.count(C[1]))
                {
                    auto const& P = this->Pointers.at(C[1]);
                    if (this->Aggregate(P))
                    {
                        Pointer From = { 0, 0, C[2] };
                        if ((C[0] & 0xffff) == spv::OpCopyMemory)
                        {
                            From = this->Pointers.at(C[2]);
                        }
                        else if (N >= First + 7 &&
                            Last == ((4u << 16) | spv::OpLoad) &&
                            C[-3] == P.Type && C[-2] == C[2] &&
                            this->Pointers.count(C[-1]) &&
                            this->Code.size() >= 4 &&
                            std::find(Input.begin() + N, Input.end(), C[2]) ==
                                Input.end())
                        {
                            From = this->Pointers.at(C[-1]);
                            this->Code.resize(this->Code.size() - 4);
                        }
                        if ((From.Type && From.Type != P.Type) ||
                            !this->Copy(P, From, P.Type))
                        {
                            return false;
                        }
                        // Capture every source leaf before any publication.
                        this->Code.insert(this->Code.end(),
                            this->Writes.begin(), this->Writes.end());
                        this->Writes.clear();
                        continue;
                    }
                }
                this->Code.insert(this->Code.end(), C, C + Size);
            }
            Input.resize(First);
            Input[3] = this->Next;
            Input.insert(Input.end(), this->Declarations.begin(),
                this->Declarations.end());
            Input.insert(Input.end(), this->Code.begin(), this->Code.end());
            Trace("SM4 composite storage leaves=%u", this->Leaves);
            return true;
        }
    };
}
