/*
 * PROJECT:    Yukari
 * FILE:       ComputeCalls.h
 * PURPOSE:    Select a compute entry point and expand its SPIR-V call graph
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "ComputeStorage.h"
#include <GLSL.std.450.h>
#include <cstring>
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

    // HLSL out/inout parameters are restored at return, so two parameters
    // referring to the same address do not have SPIR-V pointer semantics.
    // Substitute actual IDs, not copies of their values. Splice structured
    // single-exit helpers into the caller before scheduling workgroup lanes.
    class ComputeCalls
    {
    private:
        using Words = std::vector<uint32_t>;
        using Map = std::unordered_map<uint32_t, uint32_t>;
        std::unordered_map<uint32_t, size_t> Functions;
        using Ids = std::unordered_set<uint32_t>;
        Ids Removed;
        Ids Retained;
        Words const& Source;
        Words Body;
        Words Variables;
        Words Decorations;
        Map Tails;
        std::unordered_set<uint32_t> Precise;
        uint32_t Next;
        uint32_t Calls = 0;
        uint32_t Blocks = 0;
        uint32_t Label = 0;

        static uint32_t Lookup(Map const& Names, uint32_t Id)
        {
            auto It = Names.find(Id);
            return It == Names.end() ? Id : It->second;
        }

        // For each permitted instruction, enumerate the ID operands only.
        // Do not substitute a coincidentally equal offset or literal index.
        static bool Rename(spv::Op Op, Words& Line, Map const& Names)
        {
            size_t First = 3;
            size_t End = Line.size();
            if (Op == spv::OpStore || Op == spv::OpCopyMemory ||
                Op == spv::OpAtomicStore || Op == spv::OpMemoryBarrier ||
                Op == spv::OpControlBarrier || Op == spv::OpImageWrite)
            {
                First = 1;
                if (((Op == spv::OpStore || Op == spv::OpCopyMemory) &&
                    End != 3) || (Op == spv::OpImageWrite && End != 4))
                {
                    return false;
                }
            }
            else if (Op == spv::OpBranch || Op == spv::OpBranchConditional ||
                Op == spv::OpLoopMerge || Op == spv::OpSelectionMerge)
            {
                First = 1;
                End = Op == spv::OpBranchConditional ? 4 :
                    Op == spv::OpLoopMerge ? 3 : 2;
            }
            else if (Op == spv::OpSwitch)
            {
                // Only 32-bit selectors are supported. Case literals must
                // not participate in ID renaming.
                if (End < 3 || !(End & 1))
                {
                    return false;
                }
                Line[1] = Lookup(Names, Line[1]);
                for (size_t K = 2; K < End; K += 2)
                {
                    Line[K] = Lookup(Names, Line[K]);
                }
                return true;
            }
            else if (Op == spv::OpCompositeExtract)
            {
                End = 4;
            }
            else if (Op == spv::OpCompositeInsert || Op == spv::OpVectorShuffle)
            {
                End = 5;
            }
            else if (Op == spv::OpExtInst)
            {
                First = 5;
            }
            else if (Collective(Op))
            {
                // Scope is a constant. GroupOperation is a literal.
                First = Op >= spv::OpGroupNonUniformIAdd ? 5 : 4;
            }
            else if (!((Op == spv::OpLoad && End == 4) ||
                (Op == spv::OpImageRead && End == 5) ||
                Op == spv::OpAccessChain || Op == spv::OpInBoundsAccessChain ||
                Op == spv::OpFunctionCall || Op == spv::OpImageTexelPointer ||
                Op == spv::OpCompositeConstruct || Op == spv::OpCopyObject ||
                Op == spv::OpPhi || Op == spv::OpTranspose ||
                Op == spv::OpVectorInsertDynamic ||
                Op == spv::OpVectorExtractDynamic ||
                (Op >= spv::OpConvertFToU && Op <= spv::OpBitCount) ||
                (Op >= spv::OpAtomicLoad && Op <= spv::OpAtomicXor)))
            {
                return false;
            }
            if (First > End || End > Line.size())
            {
                return false;
            }
            for (size_t I = First; I < End; ++I)
            {
                Line[I] = Lookup(Names, Line[I]);
            }
            return true;
        }

        // Keep complex local subgraphs intact. A function that can reach
        // workgroup state, barriers or external writes must be spliced into
        // the entry, as must all its callers. The scheduler checks immutable
        // buffer loads against the final canonical writers.
        void Isolate(uint32_t Entry)
        {
            Map Sites;
            Map Storage;
            Map Access;
            Ids Branching;
            Ids LocalRoots;
            Ids Indirect;
            Ids CopyOut;
            Ids Expand;
            std::unordered_map<uint32_t, Words> Callers;
            uint32_t Standard = 0;
            uint32_t Function = 0;
            bool Early = false;
            for (size_t I = 5; I < this->Source.size();)
            {
                auto C = this->Source.data() + I;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                auto Size = C[0] >> 16;
                I += Size;
                if (Op == spv::OpExtInstImport && Size == 6 &&
                    !::memcmp(C + 2, "GLSL.std.450", sizeof("GLSL.std.450")))
                {
                    Standard = C[1];
                }
                if (Op == spv::OpTypePointer && Size == 4)
                {
                    Storage[C[1]] = C[2];
                }
                if (!Function && Op == spv::OpVariable && Size >= 4 &&
                    (C[3] == spv::StorageClassPushConstant ||
                        C[3] == spv::StorageClassUniform ||
                        C[3] == spv::StorageClassStorageBuffer))
                {
                    Access[C[2]] = 1;
                }
                if (Op == spv::OpFunction && Size == 5)
                {
                    Function = C[2];
                    continue;
                }
                if (Op == spv::OpVariable && Size >= 4 &&
                    C[3] == spv::StorageClassFunction)
                {
                    LocalRoots.insert(C[2]);
                }
                if (Op == spv::OpFunctionCall && Size >= 4 && C[3] != Entry &&
                    this->Functions.count(C[3]))
                {
                    ++Sites[C[3]];
                    Callers[C[3]].push_back(Function);
                    // Copy-out is safe only on distinct whole Function
                    // objects, not subobjects, forwarded pointers or aliases.
                    Ids Seen;
                    for (uint32_t K = 4; K < Size; ++K)
                    {
                        if (!LocalRoots.count(C[K]) ||
                            !Seen.insert(C[K]).second)
                        {
                            Indirect.insert(C[3]);
                        }
                    }
                    continue;
                }
                if (!Function || Function == Entry)
                {
                    continue;
                }
                if (Op == spv::OpFunctionParameter && Size == 3)
                {
                    if (Storage.count(C[1]))
                    {
                        if (Storage.at(C[1]) != spv::StorageClassFunction)
                        {
                            Expand.insert(Function);
                        }
                        Access[C[2]] = 3;
                    }
                }
                else if (Op == spv::OpVariable && Size >= 4 &&
                    C[3] == spv::StorageClassFunction)
                {
                    Access[C[2]] = 2;
                }
                else if ((Op == spv::OpAccessChain ||
                    Op == spv::OpInBoundsAccessChain) && Size >= 4 &&
                    Access.count(C[3]))
                {
                    Access[C[2]] = Access.at(C[3]);
                }
                else if (Op == spv::OpStore && Size == 3 &&
                    Access.count(C[1]) && Access.at(C[1]) == 3)
                {
                    CopyOut.insert(Function);
                }
                else if (Op == spv::OpBranchConditional ||
                    Op == spv::OpSwitch)
                {
                    Branching.insert(Function);
                }
                else if (Op == spv::OpReturn || Op == spv::OpReturnValue)
                {
                    Early |= I < this->Source.size() &&
                        this->Source[I] != ((1u << 16) | spv::OpFunctionEnd);
                }
                else if (!((Op == spv::OpLoad && Size == 4 &&
                    Access.count(C[3])) || (Op == spv::OpStore && Size == 3 &&
                    Access.count(C[1]) && Access.at(C[1]) == 2) ||
                    (Op == spv::OpExtInst && Size >= 5 && Standard &&
                        C[3] == Standard &&
                        C[4] < GLSLstd450InterpolateAtCentroid &&
                        C[4] != GLSLstd450Modf && C[4] != GLSLstd450Frexp) ||
                    Op == spv::OpLabel || Op == spv::OpFunctionEnd ||
                    Op == spv::OpLine || Op == spv::OpNoLine ||
                    Op == spv::OpLoopMerge || Op == spv::OpSelectionMerge ||
                    Op == spv::OpBranch || Op == spv::OpPhi ||
                    (Op >= spv::OpVectorExtractDynamic &&
                        Op <= spv::OpTranspose) ||
                    (Op >= spv::OpConvertFToU && Op <= spv::OpBitCount)))
                {
                    Expand.insert(Function);
                }
            }
            for (auto Id : CopyOut)
            {
                if (Indirect.count(Id))
                {
                    Expand.insert(Id);
                }
            }
            Words Pending(Expand.begin(), Expand.end());
            while (!Pending.empty())
            {
                auto Id = Pending.back();
                Pending.pop_back();
                for (auto Caller : Callers[Id])
                {
                    if (Caller != Entry && Expand.insert(Caller).second)
                    {
                        Pending.push_back(Caller);
                    }
                }
            }
            bool Complex = Early;
            for (auto Id : Branching)
            {
                Complex |= !Expand.count(Id) && Sites[Id] > 1;
            }
            if (Complex)
            {
                for (auto const& Pair : this->Functions)
                {
                    if (Pair.first != Entry && !Expand.count(Pair.first))
                    {
                        this->Retained.insert(Pair.first);
                    }
                }
            }
        }

        // Reserve all results, including forward branches and back-edge
        // values of OpPhi. Give a multi-block callee its own entry label:
        // the caller's old label must remain a valid incoming branch target.
        bool Reserve(size_t At, Map& Names)
        {
            auto First = this->Source[At + 1];
            uint32_t Count = 0;
            while (At < this->Source.size() && this->Next < 0x3fffff)
            {
                auto Code = this->Source.data() + At;
                auto Op = static_cast<spv::Op>(Code[0] & 0xffff);
                auto Length = Code[0] >> 16;
                At += Length;
                if (Op == spv::OpFunctionEnd)
                {
                    if (Count > 1)
                    {
                        this->Blocks += Count;
                        this->Label = Names.at(First);
                        this->Body.insert(this->Body.end(), {
                            (2u << 16) | spv::OpBranch, this->Label,
                            (2u << 16) | spv::OpLabel, this->Label });
                    }
                    return true;
                }
                bool Result;
                bool Typed;
                spv::HasResultAndType(Op, &Result, &Typed);
                Count += Op == spv::OpLabel;
                if (Result)
                {
                    if (Length < (Typed ? 3u : 2u))
                    {
                        return false;
                    }
                    auto Old = Code[Typed ? 2 : 1];
                    auto Id = Names[Old] = this->Next++;
                    if (this->Precise.count(Old))
                    {
                        this->Decorations.insert(this->Decorations.end(), {
                            (3u << 16) | spv::OpDecorate, Id,
                            spv::DecorationNoContraction });
                    }
                }
            }
            return false;
        }

        bool Expand(uint32_t const* Call, uint32_t Depth)
        {
            uint32_t Count = Call[0] >> 16;
            if (Count < 4 || Depth > 32 || ++this->Calls > 4096 ||
                !this->Functions.count(Call[3]))
            {
                return false;
            }
            size_t At = this->Functions.at(Call[3]);
            At += this->Source[At] >> 16;
            Map Names;
            for (uint32_t I = 4; I < Count; ++I)
            {
                if (At >= this->Source.size() || this->Source[At] !=
                    ((3u << 16) | spv::OpFunctionParameter))
                {
                    return false;
                }
                Names[this->Source[At + 2]] = Call[I];
                At += 3;
            }
            if (At >= this->Source.size() ||
                this->Source[At] != ((2u << 16) | spv::OpLabel) ||
                !this->Reserve(At, Names))
            {
                return false;
            }
            uint32_t Start = this->Label;
            uint32_t Guard = 0;
            size_t Return = 0;
            bool Linear = true;
            At += 2;
            while (At < this->Source.size() && this->Next < 0x3fffff &&
                this->Body.size() < (1u << 22))
            {
                auto Code = this->Source.data() + At;
                auto Op = static_cast<spv::Op>(Code[0] & 0xffff);
                auto Length = Code[0] >> 16;
                At += Length;
                if (Op == spv::OpLine || Op == spv::OpNoLine ||
                    Op == spv::OpNop)
                {
                    continue;
                }
                // A leading void guard can skip the entire remainder of a
                // helper. Retarget its merge to a fresh exit, not the next
                // instruction in the caller. Require a straight-line prefix
                // and the exact two edges, labels and empty return block.
                if (Linear && Op == spv::OpSelectionMerge && Length == 3 &&
                    At + 9 <= this->Source.size() && !Code[2] &&
                    Code[3] == ((4u << 16) | spv::OpBranchConditional) &&
                    Code[7] == ((2u << 16) | spv::OpLabel) &&
                    Code[9] == ((1u << 16) | spv::OpReturn) &&
                    Code[10] == ((2u << 16) | spv::OpLabel) &&
                    Code[5] == Code[8] && Code[6] == Code[11] &&
                    Code[1] == Code[11] && Code[5] != Code[6])
                {
                    Guard = this->Next++;
                    Return = At + 7;
                    this->Body.insert(this->Body.end(), { Code[0], Guard, 0 });
                    Linear = false;
                    continue;
                }
                if (Op == spv::OpBranch)
                {
                    Linear &= Length == 2 && At + 2 <= this->Source.size() &&
                        this->Source[At] == ((2u << 16) | spv::OpLabel) &&
                        this->Source[At + 1] == Code[1];
                }
                if (Op == spv::OpSelectionMerge || Op == spv::OpLoopMerge ||
                    Op == spv::OpBranchConditional)
                {
                    Linear = false;
                }
                if (Op == spv::OpReturn || Op == spv::OpReturnValue)
                {
                    if (Guard)
                    {
                        if (Op != spv::OpReturn)
                        {
                            return false;
                        }
                        this->Body.insert(this->Body.end(), {
                            (2u << 16) | spv::OpBranch, Guard });
                        if (At == Return)
                        {
                            continue;
                        }
                        this->Label = Guard;
                        this->Body.insert(this->Body.end(), {
                            (2u << 16) | spv::OpLabel, Guard });
                    }
                    if (Op == spv::OpReturnValue && Length == 2)
                    {
                        this->Body.insert(this->Body.end(), {
                            (4u << 16) | spv::OpCopyObject, Call[1], Call[2],
                            Lookup(Names, Code[1]) });
                    }
                    return At < this->Source.size() &&
                        this->Source[At] == ((1u << 16) | spv::OpFunctionEnd);
                }
                if (Op == spv::OpLabel && Length == 2)
                {
                    Start = this->Label = Names.at(Code[1]);
                    this->Body.insert(this->Body.end(), { Code[0], Start });
                    continue;
                }
                // Splitting a loop header would move the merge away from
                // the target of its back edge. Do not emit such a graph.
                if (Op == spv::OpLoopMerge && Start != this->Label)
                {
                    return false;
                }
                Words Line(Code, Code + Length);
                bool Result;
                bool Typed;
                spv::HasResultAndType(Op, &Result, &Typed);
                if (Typed && Length >= 3)
                {
                    Line[2] = Names.at(Code[2]);
                }
                if (Op == spv::OpVariable && (Length == 4 || Length == 5) &&
                    Line[3] == spv::StorageClassFunction)
                {
                    this->Variables.insert(this->Variables.end(), {
                        (4u << 16) | spv::OpVariable, Line[1], Line[2],
                        spv::StorageClassFunction });
                    if (Length == 5)
                    {
                        this->Body.insert(this->Body.end(), {
                            (3u << 16) | spv::OpStore, Line[2], Line[4] });
                    }
                }
                else if (!Rename(Op, Line, Names))
                {
                    return false;
                }
                else if (Op == spv::OpFunctionCall &&
                    !this->Retained.count(Line[3]))
                {
                    if (!this->Expand(Line.data(), Depth + 1))
                    {
                        return false;
                    }
                    if (Start != this->Label)
                    {
                        this->Tails[Start] = this->Label;
                    }
                }
                else
                {
                    this->Body.insert(this->Body.end(), Line.begin(),
                        Line.end());
                }
            }
            return false;
        }

    public:
        explicit ComputeCalls(Words const& Input) : Source(Input),
            Next(Input[3])
        {
        }

        bool Lower(Words& Input, bool& LocalCalls)
        {
            LocalCalls = false;
            bool Needed = false;
            bool Aliased = false;
            bool Called = false;
            Ids ImageTypes;
            uint32_t Entry = 0;
            size_t First = 0;
            for (size_t I = 5; I < Input.size(); I += Input[I] >> 16)
            {
                auto Code = Input.data() + I;
                auto Op = static_cast<spv::Op>(Code[0] & 0xffff);
                auto Length = Code[0] >> 16;
                if (Op == spv::OpEntryPoint && Length >= 4)
                {
                    if (Entry)
                    {
                        return true;
                    }
                    Entry = Code[2];
                }
                // Word image lowering needs the actual descriptor for each
                // read and write, not a helper's opaque texture parameter.
                if (Op == spv::OpTypeImage && Length >= 9 && Code[7] == 2)
                {
                    ImageTypes.insert(Code[1]);
                }
                if (Op == spv::OpFunctionParameter && Length == 3 &&
                    ImageTypes.count(Code[1]))
                {
                    Needed = true;
                }
                Called |= Op == spv::OpFunctionCall;
                Aliased |= Op == spv::OpDecorate && Length >= 3 &&
                    Code[2] == spv::DecorationAliased;
                Needed |= Collective(Op) || Op == spv::OpControlBarrier ||
                    Op == spv::OpMemoryBarrier || (Op >= spv::OpAtomicLoad &&
                        Op <= spv::OpAtomicXor) || (Op == spv::OpVariable &&
                            Length >= 4 &&
                            Code[3] == spv::StorageClassWorkgroup);
                if (Op == spv::OpFunction && Length == 5)
                {
                    if (!First)
                    {
                        First = I;
                    }
                    this->Functions[Code[2]] = I;
                }
            }
            if (!Called || (!Needed && !Aliased))
            {
                return true;
            }
            if (!this->Functions.count(Entry))
            {
                return false;
            }
            if (!Aliased)
            {
                this->Isolate(Entry);
            }
            if (this->Retained.size() + 1 == this->Functions.size())
            {
                LocalCalls = true;
                Trace("SM4 isolated helpers=%zu", this->Retained.size());
                return true;
            }
            Words Helpers;
            uint32_t Function = 0;
            for (size_t I = First; I < Input.size(); I += Input[I] >> 16)
            {
                auto Code = Input.data() + I;
                auto Op = static_cast<spv::Op>(Code[0] & 0xffff);
                auto Length = Code[0] >> 16;
                if (Op == spv::OpFunction && Length == 5)
                {
                    Function = Code[2];
                }
                if (this->Retained.count(Function))
                {
                    Helpers.insert(Helpers.end(), Code, Code + Length);
                }
                else if (Function != Entry)
                {
                    bool Result;
                    bool Typed;
                    spv::HasResultAndType(Op, &Result, &Typed);
                    if (Result && Length >= (Typed ? 3u : 2u))
                    {
                        this->Removed.insert(Code[Typed ? 2 : 1]);
                    }
                }
            }
            Words Output(Input.begin(), Input.begin() + 5);
            size_t Annotations = 0;
            for (size_t I = 5; I < First; I += Input[I] >> 16)
            {
                auto Code = Input.data() + I;
                auto Op = static_cast<spv::Op>(Code[0] & 0xffff);
                auto Length = Code[0] >> 16;
                if ((Op == spv::OpName || Op == spv::OpDecorate) &&
                    Length >= 3 && this->Removed.count(Code[1]))
                {
                    if (Op == spv::OpDecorate && Length == 3 &&
                        Code[2] == spv::DecorationNoContraction)
                    {
                        this->Precise.insert(Code[1]);
                        Annotations = Output.size();
                        continue;
                    }
                    if (Op == spv::OpDecorate &&
                        Code[2] != spv::DecorationAliased &&
                        Code[2] != spv::DecorationRestrict &&
                        Code[2] != spv::DecorationRelaxedPrecision)
                    {
                        return !Aliased;
                    }
                    continue;
                }
                Output.insert(Output.end(), Code, Code + Length);
            }
            size_t Locals = 0;
            uint32_t Start = 0;
            for (size_t I = this->Functions.at(Entry); I < Input.size();
                I += Input[I] >> 16)
            {
                auto Code = Input.data() + I;
                auto Op = static_cast<spv::Op>(Code[0] & 0xffff);
                if (Op == spv::OpLabel && Code[0] >> 16 == 2)
                {
                    Start = this->Label = Code[1];
                }
                if (Op == spv::OpLoopMerge && Start != this->Label)
                {
                    return !Aliased;
                }
                if (Op == spv::OpFunctionCall && (Code[0] >> 16 < 4 ||
                    !this->Retained.count(Code[3])))
                {
                    if (!Start || !this->Expand(Code, 0))
                    {
                        // Keep complex calls intact for the proven legacy
                        // paths. Never fall back to HLSL copy-out for aliasing.
                        return !Aliased;
                    }
                    if (Start != this->Label)
                    {
                        this->Tails[Start] = this->Label;
                    }
                    continue;
                }
                this->Body.insert(this->Body.end(), Code,
                    Code + (Code[0] >> 16));
                if (Op == spv::OpLabel && !Locals)
                {
                    Locals = this->Body.size();
                }
                if (Op == spv::OpFunctionEnd)
                {
                    break;
                }
            }
            if (!Locals)
            {
                return false;
            }
            // A split changes outgoing edges only. Update predecessor labels
            // after all expansions, including phis preceding their back edge.
            if (this->Blocks)
            {
                for (size_t I = 0; I < this->Body.size();)
                {
                    auto Code = this->Body.data() + I;
                    auto Length = Code[0] >> 16;
                    if ((Code[0] & 0xffff) == spv::OpPhi)
                    {
                        for (uint32_t K = 4; K < Length; K += 2)
                        {
                            Code[K] = Lookup(this->Tails, Code[K]);
                        }
                    }
                    I += Length;
                }
                Trace("SM4 helper blocks=%u split=%zu precise=%zu",
                    this->Blocks, this->Tails.size(),
                    this->Decorations.size() / 3);
            }
            Output.insert(Output.begin() + Annotations,
                this->Decorations.begin(), this->Decorations.end());
            Output[3] = this->Next;
            auto Split = this->Body.begin() + Locals;
            Output.insert(Output.end(), this->Body.begin(), Split);
            Output.insert(Output.end(), this->Variables.begin(),
                this->Variables.end());
            Output.insert(Output.end(), Split, this->Body.end());
            if (!Helpers.empty())
            {
                Output.insert(Output.end(), Helpers.begin(), Helpers.end());
                LocalCalls = true;
                Trace("SM4 mixed helpers=%zu", this->Retained.size());
            }
            Input.swap(Output);
            Trace("SM4 calls expanded=%u aliased=%u", this->Calls,
                Aliased ? 1u : 0u);
            return true;
        }
    };
}
