/*
 * PROJECT:    Yukari
 * FILE:       ComputeEntry.h
 * PURPOSE:    Scope workgroup storage and synchronization to one entry point
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "ComputeStorage.h"
#include <unordered_map>
#include <unordered_set>

namespace Yukari
{
    // SPIR-V before 1.4 does not list Workgroup variables in OpEntryPoint.
    // Follow actual calls and root pointers, not the interface variable set
    // or arbitrary words that happen to have the same value as an ID.
    inline bool SelectComputeEntry(std::vector<uint32_t>& Words,
        char const* Name)
    {
        using Ids = std::unordered_set<uint32_t>;
        Ids Shared;
        std::unordered_map<uint32_t, size_t> Functions;
        uint32_t Entry = 0;
        uint32_t Entries = 0;
        size_t First = 0;
        for (size_t N = 5; N < Words.size(); N += Words[N] >> 16)
        {
            auto C = Words.data() + N;
            auto Op = static_cast<spv::Op>(C[0] & 0xffff);
            auto Count = C[0] >> 16;
            if (Op == spv::OpEntryPoint && Count >= 4)
            {
                ++Entries;
                auto Text = reinterpret_cast<char const*>(C + 3);
                if (C[1] == spv::ExecutionModelGLCompute &&
                    ::memchr(Text, 0, (Count - 3) * sizeof(uint32_t)) &&
                    !::strcmp(Name, Text))
                {
                    Entry = C[2];
                }
            }
            if (Op == spv::OpVariable && Count >= 4 &&
                C[3] == spv::StorageClassWorkgroup)
            {
                Shared.insert(C[2]);
            }
            if (Op == spv::OpFunction && Count == 5)
            {
                if (!First)
                {
                    First = N;
                }
                Functions[C[2]] = N;
            }
        }
        if (!Entry || !Functions.count(Entry))
        {
            return false;
        }
        if (Functions.size() == 1 && Shared.empty() && Entries == 1)
        {
            return true;
        }
        Ids Live;
        std::vector<uint32_t> Pending = { Entry };
        while (!Pending.empty())
        {
            auto Id = Pending.back();
            Pending.pop_back();
            if (!Live.insert(Id).second)
            {
                continue;
            }
            for (size_t I = Functions.at(Id); I < Words.size();
                I += Words[I] >> 16)
            {
                auto C = Words.data() + I;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                auto Count = C[0] >> 16;
                if (Op == spv::OpFunctionEnd)
                {
                    break;
                }
                if (Op == spv::OpFunctionCall && Count >= 4)
                {
                    Pending.push_back(C[3]);
                    for (uint32_t K = 4; K < Count; ++K)
                    {
                        Shared.erase(C[K]);
                    }
                }
                else if (Count >= 3 && (Op == spv::OpCopyMemory ||
                    Op == spv::OpCopyMemorySized))
                {
                    Shared.erase(C[1]);
                    Shared.erase(C[2]);
                }
                else if (Count >= 2 && (Op == spv::OpStore ||
                    Op == spv::OpAtomicStore))
                {
                    Shared.erase(C[1]);
                }
                else if (Count >= 4 && (Op == spv::OpLoad ||
                    Op == spv::OpAccessChain || Op == spv::OpCopyObject ||
                    Op == spv::OpInBoundsAccessChain ||
                    (Op >= spv::OpAtomicLoad && Op <= spv::OpAtomicXor)))
                {
                    Shared.erase(C[3]);
                }
            }
        }
        if (Live.size() == Functions.size() && Shared.empty() && Entries == 1)
        {
            return true;
        }
        Ids Removed = Shared;
        std::vector<uint32_t> Body;
        bool Keep = false;
        for (size_t I = First; I < Words.size(); I += Words[I] >> 16)
        {
            auto C = Words.data() + I;
            auto Op = static_cast<spv::Op>(C[0] & 0xffff);
            auto Count = C[0] >> 16;
            if (Op == spv::OpFunction && Count == 5)
            {
                Keep = Live.count(C[2]) != 0;
            }
            if (Keep)
            {
                Body.insert(Body.end(), C, C + Count);
            }
            else
            {
                bool Result;
                bool Typed;
                spv::HasResultAndType(Op, &Result, &Typed);
                if (Result && Count >= (Typed ? 3u : 2u))
                {
                    Removed.insert(C[Typed ? 2 : 1]);
                }
            }
        }
        std::vector<uint32_t> Output(Words.begin(), Words.begin() + 5);
        for (size_t I = 5; I < First; I += Words[I] >> 16)
        {
            auto C = Words.data() + I;
            auto Op = static_cast<spv::Op>(C[0] & 0xffff);
            auto Count = C[0] >> 16;
            if ((Op == spv::OpEntryPoint && Count >= 3 && C[2] != Entry) ||
                ((Op == spv::OpExecutionMode || Op == spv::OpExecutionModeId)
                    && Count >= 2 && C[1] != Entry) ||
                ((Op == spv::OpName || Op == spv::OpDecorate) &&
                    Count >= 2 && Removed.count(C[1])) ||
                (Op == spv::OpVariable && Count >= 4 && Shared.count(C[2])))
            {
                continue;
            }
            Output.insert(Output.end(), C, C + Count);
        }
        Output.insert(Output.end(), Body.begin(), Body.end());
        Words.swap(Output);
        Trace("SM4 compute entries=%u functions=%zu/%zu unusedShared=%zu",
            Entries, Live.size(), Functions.size(), Shared.size());
        return true;
    }
}
