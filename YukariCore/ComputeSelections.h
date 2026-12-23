/*
 * PROJECT:    Yukari
 * FILE:       ComputeSelections.h
 * PURPOSE:    Resolve specialized control flow before inlining barriers
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "ComputeStorage.h"
#include <unordered_map>

namespace Yukari
{
    // A switch whose labels all name the default block always takes one
    // edge. FXC can discard a default-only switch, or reject the equivalent
    // one-trip do/while. Keep the selector computation and the original
    // predecessor label for Phi. Only 32-bit case literals are handled.
    inline void CollapseSwitches(std::vector<uint32_t>& Words)
    {
        for (size_t I = 5; I < Words.size(); I += Words[I] >> 16)
        {
            auto C = Words.data() + I;
            if (C[0] == ((4u << 16) | spv::OpTypeInt) && C[2] > 32)
            {
                return;
            }
            if (C[0] == ((3u << 16) | spv::OpSelectionMerge))
            {
                // Flatten is advisory. A forced HLSL [flatten] rejects
                // conditional side effects, including stream writes (X3705).
                C[2] &= ~uint32_t(spv::SelectionControlFlattenMask);
            }
            if (C[0] != ((3u << 16) | spv::OpSelectionMerge) ||
                Words.size() - I < 8 || (C[3] & 0xffff) != spv::OpSwitch)
            {
                continue;
            }
            auto End = 3 + (C[3] >> 16);
            if (End < 6 || End % 2 || Words.size() - I - 2 < End ||
                C[End] != ((2u << 16) | spv::OpLabel) || C[End + 1] != C[5])
            {
                continue;
            }
            uint32_t K = 7;
            while (K < End && C[K] == C[5])
            {
                K += 2;
            }
            if (K < End)
            {
                continue;
            }
            // Require a single body block with a direct edge to the merge.
            for (size_t At = I + End + 2; At < Words.size();
                At += Words[At] >> 16)
            {
                auto Op = Words[At] & 0xffff;
                if (Op == spv::OpLabel || Op == spv::OpFunctionEnd)
                {
                    break;
                }
                if (Words[At] == ((2u << 16) | spv::OpBranch) &&
                    Words[At + 1] == C[1])
                {
                    auto Target = C[5];
                    std::fill_n(C, End - 2, (1u << 16) | spv::OpNop);
                    C[End - 2] = (2u << 16) | spv::OpBranch;
                    C[End - 1] = Target;
                    Trace("SM4 single-target switch lowered");
                    break;
                }
            }
        }
    }

    // Eliminate only selections with a proven, pipeline-constant condition.
    // A dead arm can reference a completely different synchronization graph.
    // Do this before walking the call graph, not by deleting emitted HLSL.
    class ComputeSelections
    {
    private:
        using Words = std::vector<uint32_t>;
        using Values = std::unordered_map<uint32_t, uint32_t>;
        struct Block
        {
            uint32_t Condition = 0;
            uint32_t Yes = 0;
            uint32_t No = 0;
            uint32_t Target = 0;
            bool Selection = false;
            bool Live = false;
        };
        std::unordered_map<uint32_t, Block> Blocks;
        Values Constants;
        Words Roots;
        std::vector<std::pair<uint32_t, size_t>> Phis;
        uint32_t Arguments = 0;

        void Evaluate(uint32_t Op, uint32_t Id, uint32_t Left, uint32_t Right)
        {
            auto& Known = this->Constants;
            if (!Known.count(Left) || !Known.count(Right))
            {
                return;
            }
            auto A = Known.at(Left);
            auto B = Known.at(Right);
            switch (Op)
            {
            case spv::OpIAdd: Known[Id] = A + B; break;
            case spv::OpISub: Known[Id] = A - B; break;
            case spv::OpIMul: Known[Id] = A * B; break;
            case spv::OpIEqual: Known[Id] = A == B; break;
            case spv::OpINotEqual: Known[Id] = A != B; break;
            case spv::OpULessThan: Known[Id] = A < B; break;
            case spv::OpULessThanEqual: Known[Id] = A <= B; break;
            case spv::OpUGreaterThan: Known[Id] = A > B; break;
            case spv::OpUGreaterThanEqual: Known[Id] = A >= B; break;
            case spv::OpLogicalAnd: Known[Id] = A && B; break;
            case spv::OpLogicalOr: Known[Id] = A || B; break;
            default: break;
            }
        }

        // GLSL by-value arguments are often passed indirectly. Require a
        // fresh Function scalar, one assignment in the same block before
        // its only call, and a callee parameter used solely by plain loads.
        // Account for every call site not proven dead by specialization.
        void Propagate(Words const& Input, size_t First,
            std::unordered_set<uint32_t> const& Scalars)
        {
            std::unordered_map<uint32_t, Words> Params;
            std::unordered_map<uint32_t, Words> Actuals;
            std::unordered_set<uint32_t> Locals;
            Values Uses;
            Values Stores;
            Values BlockOf;
            uint32_t Function = 0;
            uint32_t Label = 0;
            for (size_t I = First; I < Input.size(); I += Input[I] >> 16)
            {
                auto C = Input.data() + I;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                auto Count = C[0] >> 16;
                if (Op == spv::OpFunction && Count == 5)
                {
                    Function = C[2];
                }
                if (Op == spv::OpFunctionParameter && Count == 3)
                {
                    Params[Function].push_back(C[2]);
                }
                if (Op == spv::OpLabel && Count == 2)
                {
                    Label = C[1];
                }
                if (Op == spv::OpVariable && Count == 4 &&
                    C[3] == spv::StorageClassFunction)
                {
                    Locals.insert(C[2]);
                }
                if (Op == spv::OpStore && Count == 3 && Locals.count(C[1]))
                {
                    Stores[C[1]] = C[2];
                    BlockOf[C[1]] = Label;
                }
                if (Op == spv::OpFunctionCall && Count >= 4 &&
                    this->Blocks.at(Label).Live)
                {
                    Actuals[C[3]].push_back(static_cast<uint32_t>(I));
                    for (uint32_t K = 4; K < Count; ++K)
                    {
                        if (BlockOf[C[K]] != Label)
                        {
                            Locals.erase(C[K]);
                        }
                    }
                }
                // Counting literals as possible aliases is conservative.
                // Exempt plain loads only for the formal, not the local.
                for (uint32_t K = 1; K < Count; ++K)
                {
                    if (Op != spv::OpLoad || Count != 4 || K != 3 ||
                        Locals.count(C[K]))
                    {
                        ++Uses[C[K]];
                    }
                }
            }
            Values Formal;
            for (uint32_t Round = 0; Round < 8; ++Round)
            {
                auto Before = this->Constants.size();
                for (auto const& Pair : Actuals)
                {
                    auto const& List = Params[Pair.first];
                    for (size_t K = 0; K < List.size(); ++K)
                    {
                        if (Uses[List[K]] != 1 || Formal.count(List[K]))
                        {
                            continue;
                        }
                        auto& Known = this->Constants;
                        uint32_t Id = 0;
                        for (auto At : Pair.second)
                        {
                            if ((Input[At] >> 16) != List.size() + 4)
                            {
                                return;
                            }
                            auto Ptr = Input[At + 4 + K];
                            auto Value = Stores[Ptr];
                            if (!Locals.count(Ptr) || Uses[Ptr] != 3 ||
                                !Known.count(Value) || (Id &&
                                    Known.at(Id) != Known.at(Value)))
                            {
                                Id = 0;
                                break;
                            }
                            Id = Value;
                        }
                        if (Id)
                        {
                            Formal[List[K]] = Known.at(Id);
                            ++this->Arguments;
                        }
                    }
                }
                for (size_t I = First; I < Input.size(); I += Input[I] >> 16)
                {
                    auto C = Input.data() + I;
                    auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                    auto Count = C[0] >> 16;
                    if (Op == spv::OpLoad && Count == 4 &&
                        Scalars.count(C[1]) && Formal.count(C[3]))
                    {
                        this->Constants[C[2]] = Formal.at(C[3]);
                    }
                    else if (Count == 5 && Scalars.count(C[1]))
                    {
                        this->Evaluate(Op, C[2], C[3], C[4]);
                    }
                }
                if (this->Constants.size() == Before)
                {
                    break;
                }
            }
        }

        bool Inspect(Words const& Input, VkSpecializationInfo const* Info)
        {
            spirv_cross::CompilerHLSL Compiler(Input);
            if (!ApplySpecialization(Compiler, Info, false))
            {
                return false;
            }
            std::unordered_set<uint32_t> Scalars;
            uint32_t Current = 0;
            size_t First = 0;
            bool Root = false;
            for (size_t I = 5; I < Input.size(); I += Input[I] >> 16)
            {
                auto C = Input.data() + I;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                auto Count = C[0] >> 16;
                if ((Op == spv::OpTypeInt && Count == 4 && C[2] == 32) ||
                    (Op == spv::OpTypeBool && Count == 2))
                {
                    Scalars.insert(C[1]);
                }
                if (((Count == 4 && (Op == spv::OpConstant ||
                    Op == spv::OpSpecConstant)) || (Count == 3 &&
                    (Op == spv::OpConstantTrue || Op == spv::OpConstantFalse ||
                        Op == spv::OpSpecConstantTrue ||
                        Op == spv::OpSpecConstantFalse))) &&
                    Scalars.count(C[1]))
                {
                    auto& Value = Compiler.get_constant(C[2]);
                    this->Constants[C[2]] = Value.scalar();
                }
                if (Op == spv::OpSpecConstantOp && Count == 6 &&
                    Scalars.count(C[1]))
                {
                    this->Evaluate(C[3], C[2], C[4], C[5]);
                }
                if (Op == spv::OpFunction)
                {
                    First = First ? First : I;
                    Root = true;
                }
                if (Op == spv::OpLabel && Count == 2)
                {
                    Current = C[1];
                    this->Blocks.emplace(Current, Block{});
                    if (Root)
                    {
                        this->Roots.push_back(Current);
                        Root = false;
                    }
                }
                if (Op == spv::OpSelectionMerge)
                {
                    this->Blocks.at(Current).Selection = true;
                }
                if (Op == spv::OpBranchConditional && Count >= 4)
                {
                    auto& B = this->Blocks.at(Current);
                    B.Condition = C[1];
                    B.Yes = C[2];
                    B.No = C[3];
                }
                if (Op == spv::OpBranch && Count == 2)
                {
                    this->Blocks.at(Current).Yes = C[1];
                }
                if (Op == spv::OpPhi && Count >= 5 && Count % 2)
                {
                    this->Phis.emplace_back(Current, I);
                }
                if (Op == spv::OpSwitch || Op == spv::OpGroupDecorate ||
                    Op == spv::OpGroupMemberDecorate)
                {
                    return false;
                }
            }
            if (First)
            {
                // First remove known-dead callers from the argument meet.
                // Distinct constants on two live edges still cannot fold.
                for (uint32_t N = 0; N < 32 && this->Resolve(Input); ++N)
                {
                }
                this->Propagate(Input, First, Scalars);
            }
            return true;
        }

        bool Edge(uint32_t From, uint32_t To) const
        {
            auto const& B = this->Blocks.at(From);
            return B.Live && (!B.Target || B.Target == To);
        }

        // A short-circuit expression can feed another selection through a
        // phi. Only propagate when every remaining input agrees. Unknown
        // edges (including back edges) stay live until proven otherwise.
        bool Resolve(Words const& Input)
        {
            for (auto& Pair : this->Blocks)
            {
                Pair.second.Live = false;
            }
            Words Pending = this->Roots;
            while (!Pending.empty())
            {
                auto& B = this->Blocks.at(Pending.back());
                Pending.pop_back();
                if (B.Live || !B.Yes)
                {
                    B.Live = true;
                    continue;
                }
                B.Live = true;
                if (B.Selection && this->Constants.count(B.Condition))
                {
                    B.Target = this->Constants.at(B.Condition) ? B.Yes : B.No;
                    Pending.push_back(B.Target);
                }
                else
                {
                    Pending.push_back(B.Yes);
                    if (B.No)
                    {
                        Pending.push_back(B.No);
                    }
                }
            }
            bool Changed = false;
            for (auto const& Phi : this->Phis)
            {
                auto C = Input.data() + Phi.second;
                if (!this->Blocks.at(Phi.first).Live ||
                    this->Constants.count(C[2]))
                {
                    continue;
                }
                uint32_t Id = 0;
                for (uint32_t K = 3; K < C[0] >> 16; K += 2)
                {
                    if (this->Edge(C[K + 1], Phi.first))
                    {
                        auto const& Known = this->Constants;
                        if (!Known.count(C[K]) ||
                            (Id && Known.at(Id) != Known.at(C[K])))
                        {
                            Id = 0;
                            break;
                        }
                        Id = C[K];
                    }
                }
                if (Id)
                {
                    this->Constants[C[2]] = this->Constants.at(Id);
                    Changed = true;
                }
            }
            return Changed;
        }

    public:
        void Lower(Words& Input, VkSpecializationInfo const* Info,
            bool Subgroups)
        {
            bool Calls = false;
            // A collective suspends a lane even without a workgroup barrier.
            bool Barrier = Subgroups;
            // SubgroupInputs has also materialized fixed-width builtins
            // as ordinary constants. Fold their helper exits before the
            // call graph is checked for barriers and multiple returns.
            bool Specialized = Subgroups;
            for (size_t I = 5; I < Input.size(); I += Input[I] >> 16)
            {
                auto Op = static_cast<spv::Op>(Input[I] & 0xffff);
                Calls |= Op == spv::OpFunctionCall;
                Barrier |= Op == spv::OpControlBarrier;
                Specialized |= Op == spv::OpSpecConstantOp;
            }
            if (!Calls || !Barrier || !Specialized ||
                !this->Inspect(Input, Info))
            {
                return;
            }
            for (uint32_t N = 0; N < 32 && this->Resolve(Input); ++N)
            {
            }
            if (this->Arguments)
            {
                Trace("SM4 constant arguments=%u", this->Arguments);
            }
            Words Body;
            std::unordered_set<uint32_t> Removed;
            size_t First = 0;
            uint32_t Current = 0;
            uint32_t Folded = 0;
            uint32_t Dead = 0;
            for (size_t I = 5; I < Input.size(); I += Input[I] >> 16)
            {
                auto C = Input.data() + I;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                auto Size = C[0] >> 16;
                if (!First)
                {
                    if (Op != spv::OpFunction)
                    {
                        continue;
                    }
                    First = I;
                }
                if (Op == spv::OpLabel && Size == 2)
                {
                    Current = C[1];
                }
                if (Op == spv::OpFunctionEnd)
                {
                    Current = 0;
                }
                if (!Current)
                {
                    Body.insert(Body.end(), C, C + Size);
                    continue;
                }
                auto const& B = this->Blocks.at(Current);
                if (!B.Live)
                {
                    Dead += Op == spv::OpLabel;
                    bool Result;
                    bool Typed;
                    spv::HasResultAndType(Op, &Result, &Typed);
                    if (Result && Size >= (Typed ? 3u : 2u))
                    {
                        Removed.insert(C[Typed ? 2 : 1]);
                    }
                    continue;
                }
                if (B.Target && Op == spv::OpSelectionMerge)
                {
                    continue;
                }
                if (B.Target && Op == spv::OpBranchConditional)
                {
                    Body.insert(Body.end(), { (2u << 16) | spv::OpBranch,
                        B.Target });
                    ++Folded;
                    continue;
                }
                // Keep mandatory merge and continue labels. Leave the whole
                // original module intact if any would become unreachable.
                if ((Op == spv::OpSelectionMerge || Op == spv::OpLoopMerge) &&
                    (Size < 3 || !this->Blocks.at(C[1]).Live ||
                        (Op == spv::OpLoopMerge &&
                            !this->Blocks.at(C[2]).Live)))
                {
                    return;
                }
                if (Op == spv::OpPhi && Size >= 5 && Size % 2)
                {
                    auto Start = Body.size();
                    Body.insert(Body.end(), C, C + 3);
                    for (uint32_t K = 3; K < Size; K += 2)
                    {
                        if (this->Edge(C[K + 1], Current))
                        {
                            Body.insert(Body.end(), { C[K], C[K + 1] });
                        }
                    }
                    auto Count = static_cast<uint32_t>(Body.size() - Start);
                    if (Count < 5)
                    {
                        return;
                    }
                    Body[Start] = (Count << 16) | spv::OpPhi;
                    continue;
                }
                Body.insert(Body.end(), C, C + Size);
            }
            if (!Folded)
            {
                return;
            }
            Words Output(Input.begin(), Input.begin() + 5);
            for (size_t I = 5; I < First; I += Input[I] >> 16)
            {
                auto C = Input.data() + I;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                if ((Op == spv::OpDecorate || Op == spv::OpName) &&
                    C[0] >> 16 >= 2 && Removed.count(C[1]))
                {
                    continue;
                }
                Output.insert(Output.end(), C, C + (C[0] >> 16));
            }
            Output.insert(Output.end(), Body.begin(), Body.end());
            Input.swap(Output);
            Trace("SM4 specialized selections=%u deadBlocks=%u", Folded, Dead);
        }
    };
}
