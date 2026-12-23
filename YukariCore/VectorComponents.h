/*
 * PROJECT:    Yukari
 * FILE:       VectorComponents.h
 * PURPOSE:    Address local SPIR-V vector components on Shader Model 4
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "IndexedStores.h"
#include <unordered_map>

namespace Yukari
{
    // A block name is a cbuffer, not an HLSL value type. Eliminate a
    // temporary block whose only use is extracting one of its members.
    inline void ExtractBlockMember(
        std::vector<uint32_t>& Words,
        size_t Offset)
    {
        auto Make = Words.data() + Offset;
        auto Size = Make[0] >> 16;
        size_t Read = 0;
        for (size_t I = 5; I < Words.size(); I += Words[I] >> 16)
        {
            auto C = Words.data() + I;
            auto N = C[0] >> 16;
            if (I == Offset || std::find(C + 1, C + N, Make[2]) == C + N)
            {
                continue;
            }
            if (Read || I < Offset || N < 5 ||
                (C[0] & 0xffff) != spv::OpCompositeExtract ||
                C[3] != Make[2] || C[4] >= Size - 3)
            {
                return;
            }
            Read = I;
        }
        if (Read)
        {
            auto C = Words.data() + Read;
            auto N = C[0] >> 16;
            C[3] = Make[C[4] + 3];
            C[0] = ((N - 1) << 16) | (N == 5 ? spv::OpCopyObject :
                spv::OpCompositeExtract);
            std::move(C + 5, C + N, C + 4);
            C[N - 1] = (1u << 16) | spv::OpNop;
            std::fill_n(Make, Size, (1u << 16) | spv::OpNop);
        }
    }

    // An SM4 temporary can be indexed by register but not by component.
    // Resolve Function pointers before Cross builds HLSL l-values (X3550).
    // Keep the index and RHS as single SSA values. Never widen a write to
    // shared or external storage, where another lane may own a component.
    // A matrix is handled as a composite of columns. SPIR-V 1.0 requires
    // the vector select condition to have as many lanes as the column.
    inline bool LowerComponents(
        std::vector<uint32_t>& Words,
        spv::ExecutionModel Model = spv::ExecutionModelGLCompute)
    {
        struct Vector
        {
            uint32_t Type;
            uint32_t Element;
            uint32_t Width;
            uint32_t Rows;
        };
        std::unordered_map<uint32_t, Vector> Types;
        std::unordered_map<uint32_t, uint32_t> Indices;
        std::unordered_map<uint32_t, size_t> Access;
        std::unordered_set<uint32_t> Blocks;
        std::unordered_set<uint32_t> Locals;
        uint32_t Integer[2] = {};
        uint32_t Constants[2][4] = {};
        uint32_t Boolean = 0;
        uint32_t Conditions[5] = {};
        uint32_t Next = Words[3];
        std::vector<uint32_t> Globals;
        std::vector<uint32_t> Output;
        size_t First = 0;
        size_t Start = 0;
        uint32_t Reads = 0;
        uint32_t Writes = 0;
        bool Vertex = Model == spv::ExecutionModelVertex;
        bool Compute = Model == spv::ExecutionModelGLCompute;
        bool Indexed = false;
        for (size_t N = 5; N < Words.size(); N += Words[N] >> 16)
        {
            auto C = Words.data() + N;
            auto Op = static_cast<spv::Op>(C[0] & 0xffff);
            auto Size = C[0] >> 16;
            // AtomicOrder preserves the original relaxed CAS loop for
            // packed stores. The proof needs its exact lane assignment.
            if (Op == spv::OpAtomicCompareExchange)
            {
                return true;
            }
            if (Op == spv::OpDecorate && Size == 3 &&
                C[2] == spv::DecorationBlock)
            {
                Blocks.insert(C[1]);
            }
            if (Op == spv::OpCompositeConstruct && Size >= 4 &&
                Blocks.count(C[1]))
            {
                ExtractBlockMember(Words, N);
                continue;
            }
            if (Op == spv::OpTypeBool && Size == 2)
            {
                Boolean = C[1];
            }
            if (Op == spv::OpTypeInt && Size == 4 && C[2] == 32 && C[3] < 2)
            {
                Integer[C[3]] = C[1];
            }
            if (Op == spv::OpTypeVector && Size == 4 && C[3] >= 2 && C[3] <= 4)
            {
                Types[C[1]] = { C[1], C[2], C[3], 0 };
                if (C[2] == Boolean)
                {
                    Conditions[C[3]] = C[1];
                }
            }
            if (Op == spv::OpTypeMatrix && Size == 4 && C[3] >= 2 &&
                C[3] <= 4 && Types.count(C[2]))
            {
                Types[C[1]] = { C[1], C[2], C[3], Types.at(C[2]).Width };
            }
            // A vertex invocation owns its whole output until it returns.
            // Treat dynamically indexed output components like temporaries,
            // not like potentially shared resource stores.
            if (Op == spv::OpTypePointer && Size == 4 && Types.count(C[3]) &&
                (C[2] == spv::StorageClassFunction ||
                    (Vertex && C[2] == spv::StorageClassOutput)))
            {
                Types[C[1]] = Types.at(C[3]);
            }
            if (Vertex && Op == spv::OpVariable && Size >= 4 &&
                C[3] == spv::StorageClassOutput && Types.count(C[1]))
            {
                Types[C[2]] = Types.at(C[1]);
            }
            if (Op == spv::OpVariable && Size >= 4 &&
                (C[3] == spv::StorageClassPrivate ||
                    C[3] == spv::StorageClassFunction))
            {
                Locals.insert(C[2]);
            }
            if (!First && Op == spv::OpFunction)
            {
                First = N;
            }
            if (!First)
            {
                continue;
            }
            bool Result;
            bool Typed;
            spv::HasResultAndType(Op, &Result, &Typed);
            if (Typed && Size >= 3 &&
                (C[1] == Integer[0] || C[1] == Integer[1]))
            {
                Indices[C[2]] = C[1] == Integer[1];
            }
            if ((Op == spv::OpVariable || Op == spv::OpFunctionParameter) &&
                Size >= 3 && Types.count(C[1]) && Types.at(C[1]).Type != C[1])
            {
                Types[C[2]] = Types.at(C[1]);
            }
            auto Chain = Op == spv::OpAccessChain ||
                Op == spv::OpInBoundsAccessChain;
            Indexed |= Chain && (Size == 6 || (Compute && Size == 5)) &&
                Locals.count(C[3]);
            if (Chain && Size == 5 && Types.count(C[3]) && Indices.count(C[4]))
            {
                Access[C[2]] = N;
            }
            bool Store = Op == spv::OpStore && Size == 3;
            if (!Store && !(Op == spv::OpLoad && Size == 4))
            {
                continue;
            }
            auto It = Access.find(C[Store ? 1 : 3]);
            if (It == Access.end())
            {
                continue;
            }
            if (Next > 0x3fffff - 32)
            {
                return false;
            }
            Output.insert(Output.end(), Words.begin() + Start,
                Words.begin() + N);
            Start = N + Size;
            auto Pointer = Words.data() + It->second;
            auto Base = Pointer[3];
            auto Index = Pointer[4];
            auto Sign = Indices.at(Index);
            auto V = Types.at(Base);
            if (!Boolean)
            {
                Boolean = Next++;
                Globals.insert(Globals.end(), {
                    (2u << 16) | spv::OpTypeBool, Boolean });
            }
            auto Old = Next++;
            Output.insert(Output.end(), {
                (4u << 16) | spv::OpLoad, V.Type, Old, Base });
            uint32_t Parts[4] = {};
            for (uint32_t K = 0; K < V.Width; ++K)
            {
                auto Part = Next++;
                Output.insert(Output.end(), {
                    (5u << 16) | spv::OpCompositeExtract, V.Element, Part,
                    Old, K });
                if (!Store && !K)
                {
                    Parts[K] = Part;
                    continue;
                }
                auto& Id = Constants[Sign][K];
                if (!Id)
                {
                    Id = Next++;
                    Globals.insert(Globals.end(), {
                        (4u << 16) | spv::OpConstant, Integer[Sign], Id, K });
                }
                auto Test = Next++;
                Output.insert(Output.end(), {
                    (5u << 16) | spv::OpIEqual, Boolean, Test, Index, Id });
                if (V.Rows)
                {
                    auto& Mask = Conditions[V.Rows];
                    if (!Mask)
                    {
                        Mask = Next++;
                        Globals.insert(Globals.end(), {
                            (4u << 16) | spv::OpTypeVector, Mask, Boolean,
                            V.Rows });
                    }
                    auto Compare = Test;
                    Test = Next++;
                    Output.insert(Output.end(), {
                        ((3u + V.Rows) << 16) | spv::OpCompositeConstruct,
                        Mask, Test });
                    Output.insert(Output.end(), V.Rows, Compare);
                }
                Parts[K] = !Store && K + 1 == V.Width ? C[2] : Next++;
                Output.insert(Output.end(), {
                    (6u << 16) | spv::OpSelect, V.Element, Parts[K], Test,
                    Store ? C[2] : Part, Store ? Part : Parts[K - 1] });
            }
            if (Store)
            {
                ++Writes;
                auto Value = Next++;
                Output.insert(Output.end(), {
                    ((3u + V.Width) << 16) | spv::OpCompositeConstruct,
                    V.Type, Value });
                Output.insert(Output.end(), Parts, Parts + V.Width);
                Output.insert(Output.end(), {
                    (3u << 16) | spv::OpStore, Base, Value });
            }
            else
            {
                ++Reads;
            }
        }
        if (Start)
        {
            Output.insert(Output.end(), Words.begin() + Start, Words.end());
            Output.insert(Output.begin() + First, Globals.begin(),
                Globals.end());
            Output[3] = Next;
            Words.swap(Output);
            Trace("SM4 local vector reads=%u writes=%u", Reads, Writes);
        }
        if (Indexed)
        {
            IndexedStores().Lower(Words, Compute);
        }
        return true;
    }
}
