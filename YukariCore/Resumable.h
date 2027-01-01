/*
 * PROJECT:    Yukari
 * FILE:       Resumable.h
 * PURPOSE:    Suspend and resume logical SM4 lanes at workgroup barriers
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "LaneState.h"
#include "PhaseStorage.h"
#include "StorageWrites.h"
#include "Subgroups.h"

namespace Yukari::GroupPhases
{
    // Cross emits structured HLSL. Keep the common linear phase path small;
    // for a back edge through a barrier, retain a program counter and the
    // live private state of each invocation. All decisions remain GPU work.
    class Resumable
    {
    private:
        struct Step
        {
            std::string Code;
            std::string Test;
            size_t Next = 0;
            size_t Other = 0;
            bool Suspend = false;
            size_t Rank = 0;
            std::string Reset;
        };

        SubgroupProgram const* Waves = nullptr;
        bool Strip = false;
        std::string Resume;
        size_t Rank = 0;

        std::vector<Step> Steps;
        std::vector<std::string> Lines;
        size_t Position = 0;
        uint32_t Barriers = 0;
        uint32_t Turns = 0;
        std::unordered_set<std::string> Banks;

        // In a converged region let all lanes consume a shared result before
        // starting a new round of stores to the array. This is an execution
        // order, not a SPIR-V memory dependency or an extra shader barrier.
        bool Reuses(std::string const& Line) const
        {
            auto Left = Line.find('[');
            if (this->Banks.empty() || !this->Barriers ||
                Left == std::string::npos || Line.find("] = ", Left) ==
                    std::string::npos)
            {
                return false;
            }
            auto Name = Line.substr(0, Left);
            if (!this->Banks.count(Name))
            {
                return false;
            }
            for (auto At = this->Position - 1; At;)
            {
                auto const& Before = this->Lines[--At];
                if (Before.find("WithGroupSync();") != std::string::npos)
                {
                    break;
                }
                auto Read = FindName(Before, Name);
                if (Read != std::string::npos && Before.find(" = ") < Read)
                {
                    return true;
                }
            }
            return false;
        }

        static std::string Trim(std::string const& Text)
        {
            auto First = Text.find_first_not_of(" \t");
            return First == std::string::npos ? "" : Text.substr(First,
                Text.find_last_not_of(" \t") - First + 1);
        }

        bool Take(char const* Text)
        {
            if (this->Position == this->Lines.size() ||
                this->Lines[this->Position] != Text)
            {
                return false;
            }
            ++this->Position;
            return true;
        }

        size_t NewStep()
        {
            this->Steps.emplace_back();
            this->Steps.back().Suspend = this->Waves && !this->Waves->Parallel;
            return this->Steps.size() - 1;
        }

        // Emit hints only on loops retained inside an individual step.
        // Avoid FXC retries for empty/singleton loops and avoid duplicating
        // long arithmetic loops for every case of the state machine.
        std::string LocalHint(std::string const& Line) const
        {
            if (!this->Waves || Line.compare(0, 10, "for (uint "))
            {
                return {};
            }
            auto End = Line.find(' ', 10);
            if (End == std::string::npos)
            {
                return {};
            }
            auto Id = Line.substr(10, End - 10);
            if (!Identifier(Id) || Line.compare(End, 3, " = "))
            {
                return {};
            }
            char* Tail;
            auto First = Line.data() + End + 3;
            auto Start = ::strtoul(First, &Tail, 10);
            auto Test = "u; " + Id + " < ";
            if (Tail == First || ::strncmp(Tail, Test.data(), Test.size()))
            {
                return {};
            }
            First = Tail + Test.size();
            auto Stop = ::strtoul(First, &Tail, 10);
            if (First == Tail || "u; " + Id + "++)" != Tail)
            {
                return {};
            }
            return Stop <= Start || Stop - Start == 1 ? "[unroll] " :
                Stop - Start >= 16 ? "[loop] " : "";
        }

        // A descending range in a retained loop can be empty on the first
        // iteration. FXC then tries to unroll the enclosing PC traversal.
        // As in SweepLoop, keep the starting point dynamic using the zero
        // origin supplied by the dispatch, without changing either bound.
        std::string LocalLine(std::string const& Line) const
        {
            if (!this->Waves && !Line.compare(0, 10, "for (uint "))
            {
                auto Equal = Line.find(" = ", 10);
                auto End = Line.find(';', 10);
                if (Equal < End && End < Line.size())
                {
                    auto Id = Line.substr(10, Equal - 10);
                    auto First = Line.substr(Equal + 3, End - Equal - 3);
                    auto Test = "; " + Id + " > ";
                    auto Step = "; " + Id + "--)";
                    if (Identifier(Id) && Identifier(First) &&
                        !Line.compare(End, Test.size(), Test) &&
                        Line.size() >= Step.size() && !Line.compare(
                            Line.size() - Step.size(), Step.size(), Step))
                    {
                        return "[loop] " + Line.substr(0, End) +
                            " + YukariSpecBits[7].x" + Line.substr(End);
                    }
                }
            }
            return this->LocalHint(Line) + Line;
        }

        // Do not turn ordinary lane-local control flow into PC transitions.
        // In particular FXC can fold a scratch initializer into the operand
        // of a division if its guard is separated by a switch back edge.
        bool Local(size_t Current, std::string const& Line)
        {
            // A folded specialization can leave an unconditional scope.
            // It has no break or continue target of its own.
            bool Scope = Line == "{";
            bool Test = !Line.compare(0, 4, "if (");
            bool Repeat = Line == "do";
            auto End = this->Position - (Scope ? 1 : 0);
            auto const& Text = this->Lines;
            if (!Scope && !Repeat && ((!Test && Line.compare(0, 5, "for (") &&
                Line.compare(0, 7, "while (")) || Line.back() != ')'))
            {
                return false;
            }
            do
            {
                if (End >= Text.size() || Text[End] != "{")
                {
                    return false;
                }
                uint32_t Depth = 0;
                uint32_t Switch = 0;
                do
                {
                    if (End >= Text.size())
                    {
                        return false;
                    }
                    auto const& S = Text[End++];
                    if (!Switch && !S.compare(0, 8, "switch ("))
                    {
                        Switch = Depth + 1;
                    }
                    if (S.find("Barrier") != std::string::npos ||
                        (this->Waves && this->Waves->Sites.count(S)) ||
                        S == "return;" || ((Scope || Test) && (S == "do" ||
                            (!Switch && S == "break;") || S == "continue;")))
                    {
                        return false;
                    }
                    Depth += S == "{";
                    Depth -= S == "}";
                    if (S == "}" && Depth < Switch)
                    {
                        Switch = 0;
                    }
                } while (Depth);
                if (!Test || End == Text.size() || Text[End] != "else")
                {
                    break;
                }
                ++End;
            } while (true);
            if (Repeat)
            {
                if (End == Text.size() || Text[End] != "} while (false);")
                {
                    return false;
                }
                ++End;
            }
            // Nested declarations cannot escape their lexical scope. Mark
            // these lines as nested for the top-level declaration scan.
            auto& Code = this->Steps[Current].Code;
            Code += this->LocalLine(Line) + "\n";
            while (this->Position < End)
            {
                auto const& Child = Text[this->Position++];
                // The parser inserted a second closing brace to separate
                // the body of a do loop from its continuation test.
                if (Child == "}" && this->Position < End &&
                    !Text[this->Position].compare(0, 9, "} while ("))
                {
                    continue;
                }
                Code += "    " + this->LocalLine(Child) + "\n";
            }
            return true;
        }

        bool Block(size_t Current, size_t Exit, size_t Break, size_t Continue,
            uint32_t Depth = 0)
        {
            if (Depth > 64 || !this->Take("{"))
            {
                return false;
            }
            this->Steps[Current].Rank = ++this->Rank;
            while (!this->Take("}"))
            {
                if (this->Position == this->Lines.size())
                {
                    return false;
                }
                auto Line = this->Lines[this->Position++];
                if (!Depth && this->Reuses(Line))
                {
                    ++this->Turns;
                    this->Steps[Current].Suspend = true;
                    auto Next = this->NewStep();
                    this->Steps[Current].Next = Next;
                    this->Steps[Next].Rank = ++this->Rank;
                    Current = Next;
                }
                bool Fence = Line == "GroupMemoryBarrier();" ||
                    Line == "DeviceMemoryBarrier();" ||
                    Line == "AllMemoryBarrier();";
                if (Fence && !this->Waves)
                {
                    continue;
                }
                bool Wave = this->Waves && this->Waves->Sites.count(Line);
                if (Wave || Fence ||
                    Line == "GroupMemoryBarrierWithGroupSync();" ||
                    Line == "DeviceMemoryBarrierWithGroupSync();" ||
                    Line == "AllMemoryBarrierWithGroupSync();")
                {
                    if (Wave)
                    {
                        auto const& Site = this->Waves->Sites.at(Line);
                        this->Steps[Current].Reset = Site.Reset;
                    }
                    this->Barriers += !(Wave || Fence);
                    this->Steps[Current].Suspend = true;
                    auto Next = this->NewStep();
                    this->Steps[Current].Next = Next;
                    this->Steps[Next].Rank = ++this->Rank;
                    Current = Next;
                }
                else if (Line == "break;" || Line == "continue;" ||
                    Line == "return;")
                {
                    auto Target = Line == "break;" ? Break :
                        Line == "continue;" ? Continue : 0;
                    if (!Target && Line != "return;")
                    {
                        return false;
                    }
                    this->Steps[Current].Next = Target;
                    return this->Take("}");
                }
                else if (this->Local(Current, Line))
                {
                    continue;
                }
                else if (!Line.compare(0, 4, "if (") && Line.back() == ')')
                {
                    auto At = this->Position;
                    if (!this->Waves && At + 3 < this->Lines.size() &&
                        this->Lines[At] == "{" &&
                        this->Lines[At + 1] == "return;" &&
                        this->Lines[At + 2] == "}" &&
                        this->Lines[At + 3] != "else")
                    {
                        // PC was cleared on entry to this step.
                        this->Steps[Current].Code += Line + " { continue; }\n";
                        this->Position += 3;
                        continue;
                    }
                    auto Yes = this->NewStep();
                    auto Next = this->NewStep();
                    this->Steps[Current].Test = Line.substr(3);
                    this->Steps[Current].Next = Yes;
                    if (!this->Block(Yes, Next, Break, Continue, Depth + 1))
                    {
                        return false;
                    }
                    auto No = Next;
                    if (this->Take("else"))
                    {
                        No = this->NewStep();
                        if (!this->Block(No, Next, Break, Continue, Depth + 1))
                        {
                            return false;
                        }
                    }
                    this->Steps[Current].Other = No;
                    this->Steps[Next].Rank = ++this->Rank;
                    Current = Next;
                }
                else if (Line == "do" || (!Line.compare(0, 5, "for (") ||
                    !Line.compare(0, 7, "while (")) && Line.back() == ')')
                {
                    auto Check = this->NewStep();
                    auto Body = this->NewStep();
                    auto Next = this->NewStep();
                    auto Advance = Check;
                    this->Steps[Current].Next = Line == "do" ? Body : Check;
                    this->Steps[Check].Next = Body;
                    this->Steps[Check].Other = Next;
                    if (Line[0] == 'f')
                    {
                        auto First = Line.find(';');
                        auto Last = Line.rfind(';');
                        if (First == Last)
                        {
                            return false;
                        }
                        auto Init = Trim(Line.substr(5, First - 5));
                        auto Update = Trim(Line.substr(Last + 1,
                            Line.size() - Last - 2));
                        if (!Init.empty())
                        {
                            this->Steps[Current].Code += Init + ";\n";
                        }
                        if (!Update.empty())
                        {
                            Advance = this->NewStep();
                            this->Steps[Advance].Code = Update + ";\n";
                            this->Steps[Advance].Next = Check;
                        }
                        this->Steps[Check].Test = Trim(Line.substr(First + 1,
                            Last - First - 1));
                    }
                    else if (Line[0] == 'w')
                    {
                        this->Steps[Check].Test = Line.substr(6);
                    }
                    if (Line != "do")
                    {
                        if (this->Waves && Advance == Check)
                        {
                            Advance = this->NewStep();
                            this->Steps[Advance].Next = Check;
                        }
                        this->Steps[Check].Rank = ++this->Rank;
                    }
                    if (!this->Block(Body, Advance, Next, Advance, Depth + 1))
                    {
                        return false;
                    }
                    if (Advance != Check || Line == "do")
                    {
                        this->Steps[Advance].Rank = ++this->Rank;
                    }
                    this->Steps[Next].Rank = ++this->Rank;
                    if (Line == "do")
                    {
                        if (this->Position == this->Lines.size())
                        {
                            return false;
                        }
                        auto Test = this->Lines[this->Position++];
                        if (Test.compare(0, 9, "} while (") ||
                            Test.size() < 12 ||
                            Test.compare(Test.size() - 2, 2, ");"))
                        {
                            return false;
                        }
                        this->Steps[Check].Test = Test.substr(8,
                            Test.size() - 9);
                    }
                    Current = Next;
                }
                else if (Line.back() == ';' &&
                    Line.find("Barrier") == std::string::npos)
                {
                    this->Steps[Current].Code += Line + "\n";
                }
                else
                {
                    return false;
                }
            }
            this->Steps[Current].Next = Exit;
            return true;
        }

        // Follow both successors, including loop back edges. A declaration
        // reinitializes the entire object, so do not propagate its old value
        // through that block. Only a use after suspension needs lane storage.
        bool Crosses(Step const& Start, std::vector<bool> const& Uses) const
        {
            std::vector<uint8_t> Seen(this->Steps.size());
            std::vector<size_t> Pending;
            auto Push = [&](size_t Index, bool Across)
            {
                uint8_t Bit = Across ? 2 : 1;
                if (Index && &this->Steps[Index] != &Start &&
                    !(Seen[Index] & Bit))
                {
                    Seen[Index] |= Bit;
                    Pending.push_back(Index * 2 + Across);
                }
            };
            Push(Start.Next, Start.Suspend);
            Push(Start.Other, Start.Suspend);
            while (!Pending.empty())
            {
                auto Key = Pending.back();
                Pending.pop_back();
                if ((Key & 1) && Uses[Key / 2])
                {
                    return true;
                }
                auto const& S = this->Steps[Key / 2];
                bool Across = (Key & 1) || S.Suspend;
                Push(S.Next, Across);
                Push(S.Other, Across);
            }
            return false;
        }

        bool Private(
            std::string& Locals,
            std::string& Scratch,
            std::string& Flush,
            std::string const& Threads,
            VkPipeline_T& Pipeline,
            std::string const& Head)
        {
            // Checkpoints encode scalar rows only. The serial scheduler
            // can keep a complete structure in a typed bank per lane.
            auto Declarations = Pipeline.CheckpointWords ? nullptr : &Head;
            LaneState State;
            std::vector<bool> Uses(this->Steps.size());
            std::vector<std::vector<size_t>> Predecessors(this->Steps.size());
            if (!this->Waves)
            {
                for (size_t I = 1; I < this->Steps.size(); ++I)
                {
                    auto const& S = this->Steps[I];
                    Predecessors[S.Next].push_back(I);
                    Predecessors[S.Other].push_back(I);
                }
            }
            for (auto& Current : this->Steps)
            {
                auto& Code = Current.Code;
                for (size_t At = 0; At < Code.size();)
                {
                    auto End = Code.find('\n', At);
                    if (!State.Parse(Code, At, End, Declarations))
                    {
                        At = End + 1;
                        continue;
                    }
                    bool Live = false;
                    for (size_t I = 0; I < this->Steps.size(); ++I)
                    {
                        auto const& S = this->Steps[I];
                        Uses[I] = (&S != &Current &&
                            State.FindReference(S.Code) != std::string::npos) ||
                            State.FindReference(S.Test) != std::string::npos;
                        Live |= Uses[I];
                    }
                    if (Live)
                    {
                        bool Save = this->Crosses(Current, Uses);
                        // Trace every use back to its declaration, including
                        // loop back edges. Mutually exclusive paths need not
                        // reserve separate banks for the entire workgroup.
                        bool Share = Save && !this->Waves;
                        if (Share)
                        {
                            std::vector<size_t> Pending;
                            for (size_t I = 1; I < Uses.size(); ++I)
                            {
                                if (Uses[I])
                                {
                                    Pending.push_back(I);
                                }
                            }
                            while (!Pending.empty())
                            {
                                auto Index = Pending.back();
                                Pending.pop_back();
                                if (&this->Steps[Index] == &Current)
                                {
                                    continue;
                                }
                                for (auto From : Predecessors[Index])
                                {
                                    if (!Uses[From])
                                    {
                                        Uses[From] = true;
                                        Pending.push_back(From);
                                    }
                                }
                            }
                        }
                        if (!State.Move(
                            Code,
                            At,
                            Save ? Locals : Scratch,
                            Threads,
                            Save,
                            true,
                            Share ? &Uses : nullptr))
                        {
                            return false;
                        }
                        for (auto& S : this->Steps)
                        {
                            State.Redirect(S.Code);
                            State.Redirect(S.Test);
                        }
                    }
                    At = Code.find('\n', At) + 1;
                }
            }
            State.Report(Threads);
            if (Pipeline.CheckpointWords)
            {
                return State.Checkpoint(Scratch, Flush, Pipeline);
            }
            this->Resume = State.SpareWord();
            State.Cache(Scratch, Flush);
            return true;
        }

        // Parallel SM4 invocations stop at the next publication. A second
        // native pass consumes a read-only snapshot of the first. PC 0
        // denotes fresh storage; terminal lanes never reissue their stores.
        bool Parallel(VkPipeline_T const& Pipeline, std::string const& Scratch,
            std::string const& Flush, std::string& Entry,
            PhaseStorage const& Storage)
        {
            if (!Storage.Lower(this->Steps, Pipeline.CheckpointWords))
            {
                Trace("Unsupported checkpoint dependencies");
                return false;
            }
            auto LaneCount = Pipeline.LocalSizeX * Pipeline.LocalSizeY *
                Pipeline.LocalSizeZ;
            Entry += R"(
uint Vertex = YukariPhysicalLane;
uint3 Relative = Group - YukariSpecBits[5].xyz;
uint Linear = Relative.x + YukariCounts.x * (Relative.y +
    YukariCounts.y * Relative.z);
uint YukariStride = YukariSpecBits[6].y;
uint YukariLaneId = Vertex + Linear * )" + std::to_string(LaneCount) +
                "u;\nuint YukariShared = YukariStride * " +
                std::to_string(Pipeline.PrivateWords) + "u + Linear * " +
                std::to_string(Pipeline.CheckpointWords) + R"(u;
uint YukariSaved = YukariPrior(YukariLaneId);
if (YukariSaved >= 0xfffffffeu) return;
uint YukariPC = max(1u, YukariSaved);
uint YukariNext = 0xffffffffu;
bool YukariInvalid = false;
)" + LaneIds(Pipeline) + Scratch;
            Entry += "[loop] while (YukariPC != 0u)\n{\n"
                "uint YukariBlock = YukariPC;\nYukariPC = 0u;\n";
            for (size_t I = 1; I < this->Steps.size(); ++I)
            {
                auto const& S = this->Steps[I];
                Entry += "if (YukariBlock == " + std::to_string(I) +
                    "u)\n{\n" + S.Code;
                auto Next = std::to_string(S.Next) + "u";
                if (!S.Test.empty())
                {
                    Next = "(" + S.Test + ") ? " + Next + " : " +
                        std::to_string(S.Other) + "u";
                }
                Entry += std::string(S.Suspend ? "YukariNext" : "YukariPC") +
                    " = " + Next + ";\n}\n";
            }
            Entry += "}\nif (YukariNext != 0xffffffffu)\n{\n" + Flush +
                "}\nYukariCheckpoint(YukariLaneId, YukariInvalid ? "
                "0xfffffffeu : YukariNext);\n";
            Trace("SM4 checkpoint shared=%u private=%u sites=%zu lanes=%u",
                Pipeline.CheckpointWords, Pipeline.PrivateWords,
                this->Waves->Sites.size(), LaneCount);
            return true;
        }

        // Rank in structured order, not allocation order. A merge waits
        // behind both arms; a loop exit waits behind all back edges. Only
        // active lanes at the same dynamic instruction share a collective.
        // A continue must wait for its siblings before testing the loop.
        bool Sweep(VkPipeline_T& Pipeline, std::string const& Threads,
            std::string const& Scratch, std::string const& Flush,
            std::string& Entry) const
        {
            auto Target = [&](size_t Index)
            {
                return Index ? std::to_string(this->Steps[Index].Rank) + "u" :
                    std::string("0xffffffffu");
            };
            for (auto const& Pair : this->Waves->Sites)
            {
                Entry += Pair.second.Declaration;
            }
            auto PC = this->Resume;
            if (PC.empty())
            {
                Entry += "uint YukariResume[" + Threads + "] = (uint[" +
                    Threads + "])0;\n";
                PC = "YukariResume[Vertex]";
            }
            Entry += "bool YukariFirst = true;\nuint YukariNext = 1u;\n"
                "[loop] while (YukariNext != 0xffffffffu)\n{\n"
                "uint YukariBlock = YukariNext;\nYukariNext = 0xffffffffu;\n";
            if (Threads == "1")
            {
                Entry += "{\nuint Vertex = 0u;\n";
            }
            else
            {
                Entry += LaneState::SweepLoop(Pipeline, std::stoul(Threads));
            }
            Entry += std::stoul(Threads) <= SubgroupWidth ?
                "const uint YukariWaveIndex = 0u;\n" :
                "uint YukariWaveIndex = Vertex >> 5u;\n";
            for (auto const& S : this->Steps)
            {
                if (!S.Reset.empty())
                {
                    Entry += "if ((Vertex & 31u) == 0u && YukariBlock == " +
                        std::to_string(S.Rank) + "u)\n{\n" + S.Reset + "}\n";
                }
            }
            auto Ids = LaneIds(Pipeline);
            if (this->Strip)
            {
                ReplaceAccess(Ids, "Vertex", "(Vertex + YukariSubgroupBase)");
            }
            Entry += "uint YukariPC = YukariFirst ? 1u : " + PC +
                ";\nif (YukariPC == YukariBlock)\n{\n" + Ids + Scratch;
            for (size_t I = 1; I < this->Steps.size(); ++I)
            {
                auto const& S = this->Steps[I];
                if (!S.Rank)
                {
                    return false;
                }
                auto Next = Target(S.Next);
                if (!S.Test.empty())
                {
                    Next = "(" + S.Test + ") ? " + Next + " : " +
                        Target(S.Other);
                }
                Entry += "if (YukariBlock == " + Target(I) + " )\n{\n" +
                    S.Code + "YukariPC = " + Next + ";\n}\n";
            }
            Entry += Flush + "}\n" + PC + " = YukariPC;\n"
                "YukariNext = min(YukariNext, YukariPC);\n}\n"
                "YukariFirst = false;\n}\n";
            Trace("SM4 subgroup sites=%zu states=%zu lanes=%s width=%u",
                this->Waves->Sites.size(), this->Rank, Threads.c_str(),
                SubgroupWidth);
            return true;
        }

    public:
        bool Lower(
            std::string const& Body,
            VkPipeline_T& Pipeline,
            std::string Threads,
            uint32_t Expected,
            std::string& Entry,
            std::unordered_set<std::string> Arrays,
            SubgroupProgram const* Program,
            bool Isolated,
            PhaseStorage const& Storage,
            std::string const& Head)
        {
            this->Waves = Program;
            // Without shared objects, fences or storage dependencies,
            // assign each complete subgroup to its own GPU invocation.
            // Only the built-ins use the original logical lane indices.
            auto Count = Pipeline.LocalSizeX * Pipeline.LocalSizeY *
                Pipeline.LocalSizeZ;
            this->Strip = Program && Isolated && Count > SubgroupWidth &&
                !(Count % SubgroupWidth);
            if (this->Strip)
            {
                Pipeline.SubgroupWorkers = Count / SubgroupWidth;
                Threads = std::to_string(SubgroupWidth);
                Trace("SM4 subgroup workers=%u", Pipeline.SubgroupWorkers);
            }
            if (FindName(Body, "return") == std::string::npos)
            {
                this->Banks.swap(Arrays);
            }
            this->Lines.emplace_back("{");
            std::string Scratch;
            for (size_t At = 0; At < Body.size();)
            {
                auto End = Body.find('\n', At);
                auto Line = Trim(Body.substr(At, End - At));
                // Loop attributes refer to the original nesting, not the
                // PC scheduler we are about to build.
                if (Line == "[unroll]" || Line == "[loop]")
                {
                    Line.clear();
                }
                if (!Line.empty())
                {
                    if (Line == "} while(false);")
                    {
                        Line = "} while (false);";
                    }
                    if (Line == "break; // unreachable workaround")
                    {
                        Line = "break;";
                    }
                    if (!Line.compare(0, 9, "} while ("))
                    {
                        this->Lines.emplace_back("}");
                    }
                    this->Lines.push_back(Line);
                }
                if (End == std::string::npos)
                {
                    break;
                }
                At = End + 1;
            }
            this->Lines.emplace_back("}");
            std::string Flush;
            this->NewStep();
            std::string Rows;
            if (!this->Block(this->NewStep(), 0, 0, 0) ||
                this->Position != this->Lines.size() ||
                this->Barriers != Expected ||
                !this->Private(Rows, Scratch, Flush, Threads, Pipeline, Head))
            {
                return false;
            }
            if (Pipeline.CheckpointWords)
            {
                return this->Parallel(Pipeline, Scratch, Flush, Entry, Storage);
            }
            Entry += Rows;
            if (Program)
            {
                return this->Sweep(Pipeline, Threads, Scratch, Flush, Entry);
            }
            if (this->Barriers)
            {
                if (this->Resume.empty())
                {
                    Entry += "uint YukariResume[" + Threads + "] = (uint[" +
                        Threads + "])0;\n";
                    this->Resume = "YukariResume[Vertex]";
                }
                Entry += "bool YukariFirst = true;\n"
                    "bool YukariMore = true;\n[loop] while (YukariMore)\n{\n"
                    "YukariMore = false;\n";
            }
            if (Threads == "1")
            {
                Pipeline.BufferInfo = true;
                Pipeline.Scalars.Words[28] = 0;
                Entry += "{\nuint Vertex = 0u;\n";
            }
            else
            {
                Entry += LaneState::SweepLoop(Pipeline, Count);
            }
            Entry += LaneIds(Pipeline) + Scratch;
            if (this->Barriers)
            {
                Entry += "uint YukariPC = YukariFirst ? 1u : " + this->Resume +
                    ";\nuint YukariSuspended = 0u;\n";
                // A spare component can hold the PC only after the lane's
                // full row has been written back.
                Flush += this->Resume + " = YukariSuspended;\n";
            }
            else
            {
                Entry += "uint YukariPC = 1u;\n";
            }
            // Independent tests on the frozen PC, not a deep if/else chain.
            // FXC can lose a stream append in a loop nested inside a switch
            // (X3557), or exceed the SM4 control-flow nesting limit (X3705).
            if (this->Steps.size() != 2 || this->Steps[1].Next ||
                this->Steps[1].Other)
            {
                Entry += "[loop] while (YukariPC != 0u)\n";
            }
            Entry += "{\nuint YukariBlock = YukariPC;\nYukariPC = 0u;\n";
            for (size_t I = 1; I < this->Steps.size(); ++I)
            {
                auto const& S = this->Steps[I];
                auto Next = std::to_string(S.Next) + "u";
                Entry += "if (YukariBlock == " + std::to_string(I) +
                    "u)\n{\n" + S.Code;
                if (!S.Test.empty())
                {
                    Next = "(" + S.Test + ") ? " + Next + " : " +
                        std::to_string(S.Other) + "u";
                }
                if (S.Suspend)
                {
                    Entry += "YukariSuspended = " + Next +
                        ";\nYukariMore = true;\n";
                    Next = "0u";
                }
                Entry += "YukariPC = " + Next + ";\n}\n";
            }
            Entry += "}\n" + Flush + "}\n";
            if (this->Barriers)
            {
                Entry += "YukariFirst = false;\n}\n";
            }
            if (this->Turns)
            {
                Trace("SM4 shared reuse turns=%u", this->Turns);
            }
            Trace("SM4 resumable states=%zu barriers=%u lanes=%s",
                this->Steps.size() - 1, this->Barriers, Threads.c_str());
            return true;
        }
    };
}
