/*
 * PROJECT:    Yukari
 * FILE:       GroupPhases.h
 * PURPOSE:    Execute converged workgroup phases in one SM4 invocation
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "StorageAccess.h"

namespace Yukari::GroupPhases
{
    // A group-local array becomes an indexable temporary, private to the
    // physical invocation. Never move device memory operations across a
    // barrier or accept a scope inferred only from the translated spelling.
    inline bool Prepare(
        spirv_cross::CompilerHLSL& Compiler,
        uint32_t const* Words,
        size_t Count)
    {
        std::vector<uint32_t> Constants(Words[3], UINT32_MAX);
        auto Literal = [&](uint32_t Id)
        {
            return Id < Constants.size() ? Constants[Id] : UINT32_MAX;
        };
        uint32_t Arrays = 0;
        uint32_t Barriers = 0;
        for (size_t N = 5; N < Count;)
        {
            auto Code = Words + N;
            uint32_t Length = Code[0] >> 16;
            auto Op = static_cast<spv::Op>(Code[0] & 0xffff);
            if (!Length || Length > Count - N)
            {
                return false;
            }
            N += Length;
            if (Op == spv::OpConstant && Length == 4 &&
                Code[2] < Constants.size())
            {
                Constants[Code[2]] = Code[3];
            }
            if (Op == spv::OpVariable)
            {
                if (Length < 4 || Code[3] == spv::StorageClassPrivate)
                {
                    return false;
                }
                if (Code[3] == spv::StorageClassWorkgroup)
                {
                    if (Length != 4)
                    {
                        return false;
                    }
                    Compiler.set_name(Code[2], "YukariShared" +
                        std::to_string(Arrays++));
                }
            }
            constexpr uint32_t Shared =
                static_cast<uint32_t>(spv::MemorySemanticsWorkgroupMemoryMask) |
                static_cast<uint32_t>(spv::MemorySemanticsAcquireReleaseMask);
            if (Op == spv::OpControlBarrier)
            {
                if (Length != 4 || Literal(Code[1]) != spv::ScopeWorkgroup ||
                    Literal(Code[2]) != spv::ScopeWorkgroup ||
                    Literal(Code[3]) != Shared)
                {
                    return false;
                }
                ++Barriers;
            }
            if (Op == spv::OpMemoryBarrier && (Length != 3 ||
                (Literal(Code[1]) != spv::ScopeDevice &&
                    Literal(Code[1]) != spv::ScopeWorkgroup) ||
                Literal(Code[2]) != Shared || N == Count ||
                (Words[N] & 0xffff) != spv::OpControlBarrier))
            {
                return false;
            }
        }
        return Arrays && Barriers;
    }

    inline size_t Close(std::string const& Text, size_t Open)
    {
        if (Open >= Text.size() || Text[Open] != '{')
        {
            return std::string::npos;
        }
        uint32_t Depth = 1;
        for (size_t N = Open + 1; N < Text.size(); ++N)
        {
            if (Text[N] == '{')
            {
                ++Depth;
            }
            if (Text[N] == '}' && !--Depth)
            {
                return N;
            }
        }
        return std::string::npos;
    }

    // A chain of returning guards followed by a final return can make
    // FXC infer an uninitialized function result (X4000).
    // Express the same two exits as exhaustive arms. Do not move anything
    // out of the original condition or change the loop's iteration count.
    inline void CloseReturns(std::string& Source)
    {
        auto Main = Source.find("void comp_main()");
        size_t Start = 0;
        uint32_t Closed = 0;
        while ((Start = Source.find("\n    if (", Start)) < Main)
        {
            ++Start;
            auto Open = Source.find('\n', Start);
            if (Open == std::string::npos || Source.compare(Open, 6,
                "\n    {"))
            {
                continue;
            }
            auto End = Close(Source, Open + 5);
            auto Final = Source.find("\n}\n", Open);
            if (End >= Final || Final >= Main ||
                !Source.compare(End + 1, 9, "\n    else"))
            {
                continue;
            }
            auto Exit = Source.rfind("\n        return ", End);
            auto Last = Source.rfind("\n    return ", Final);
            if (Exit <= Open || Exit >= End || Last <= End || Last >= Final ||
                Source.find('\n', Exit + 1) != End - 5 ||
                Source.find_first_not_of("\n }", Source.find('\n',
                    Last + 1)) < Final)
            {
                continue;
            }
            Source.insert(Final, "\n    }");
            Source.insert(End + 1, "\n    else\n    {");
            Main = Source.find("void comp_main()", End);
            Start = End + 1;
            ++Closed;
        }
        if (Closed)
        {
            Trace("SM4 explicit return arms=%u", Closed);
        }
    }

    // Only discard standalone branches whose integer specialization was
    // evaluated before Cross emitted the HLSL. No runtime branch is inferred.
    inline void RemoveInactive(
        std::string& Body,
        std::vector<uint8_t> const& Comparisons)
    {
        for (size_t Id = 0; Id < Comparisons.size(); ++Id)
        {
            if (Comparisons[Id] != 1)
            {
                continue;
            }
            auto Test = "\n    if (YukariCompare" + std::to_string(Id) +
                ")\n    {";
            auto Start = Body.find(Test);
            if (Start == std::string::npos)
            {
                continue;
            }
            auto End = Close(Body, Start + Test.size() - 1);
            if (End != std::string::npos && Body.compare(End + 1, 9,
                "\n    else"))
            {
                Body.erase(Start, End + 1 - Start);
            }
        }
    }

    inline bool Identifier(std::string const& Name)
    {
        return !Name.empty() && Name.find_first_not_of(
            "_0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") ==
            std::string::npos;
    }

    // SPIRV-Cross generates names like _75 and _750 in the same scope.
    // Neither is a reference to the other.
    inline size_t FindName(
        std::string const& Code,
        std::string const& Name,
        size_t Start = 0)
    {
        auto Word = [](char C)
        {
            return C && ::strchr("_0123456789abcdefghijklmnopqrstuvwxyz"
                "ABCDEFGHIJKLMNOPQRSTUVWXYZ", C);
        };
        if (!Name.empty())
        {
            while ((Start = Code.find(Name, Start)) != std::string::npos)
            {
                if ((!Start || !Word(Code[Start - 1])) &&
                    !Word(Code[Start + Name.size()]))
                {
                    return Start;
                }
                Start += Name.size();
            }
        }
        return std::string::npos;
    }

    inline bool WritesOutput(std::string const& Text)
    {
        return Text.find("YukariOutput.") != std::string::npos ||
            Text.find("YukariLane(") != std::string::npos ||
            Text.find("YukariHalfLane(") != std::string::npos;
    }

    // A uniform halving loop ends every iteration with a group barrier.
    // Keep the original tree and arithmetic, rather than serially summing
    // values in a different order. Only the linear lane index is live-in.
    inline bool Reduce(
        std::string const& Prefix,
        std::string const& Shared,
        std::string& Tail,
        uint32_t Threads,
        std::string& Result)
    {
        std::string Begin = "\n    for (int ";
        auto End = Tail.find(" = ", Begin.size());
        if (Tail.compare(0, Begin.size(), Begin) || End == std::string::npos ||
            Threads < 2 || (Threads & (Threads - 1)))
        {
            return false;
        }
        auto Stride = Tail.substr(Begin.size(), End - Begin.size());
        auto Header = Begin + Stride + " = " + std::to_string(Threads / 2) +
            "; " + Stride + " > 0; " + Stride + " = " + Stride +
            " >> 1)\n    {";
        auto Test = Header + "\n        if (";
        End = Tail.find(" < " + Stride + ")\n        {", Test.size());
        if (Tail.compare(0, Test.size(), Test) || End == std::string::npos)
        {
            return false;
        }
        auto Lane = Tail.substr(Test.size(), End - Test.size());
        auto Declaration = "int " + Lane + " = int(gl_LocalInvocationID.x);";
        auto Start = Prefix.find(Declaration);
        if (!Identifier(Lane) || !Identifier(Stride) ||
            Start == std::string::npos)
        {
            return false;
        }
        // Allow lane copies and block-relative indices, not mutations or
        // inout calls which would require carrying private per-lane state.
        for (auto N = Prefix.find(Lane, Start + Declaration.size());
            N != std::string::npos; N = Prefix.find(Lane, N + Lane.size()))
        {
            if ((Prefix.compare(N - 3, 3, " = ") &&
                Prefix.compare(N - 3, 3, " + ")) || Prefix[N + Lane.size()] != ';')
            {
                return false;
            }
        }
        auto Open = Tail.find('{', End);
        auto Last = Close(Tail, Open);
        std::string Finish = "\n        GroupMemoryBarrierWithGroupSync();\n    }";
        if (Last == std::string::npos ||
            Tail.compare(Last + 1, Finish.size(), Finish))
        {
            return false;
        }
        auto Step = Tail.substr(Open, Last - Open + 1);
        auto Left = Shared + "[" + Lane + "]";
        auto Right = Shared + "[" + Lane + " + " + Stride + "]";
        auto Copy = Step;
        // A direct binary combine has no temporary loads to match.
        auto Direct = "{\n            " + Left + " = max(" + Left + ", " +
            Right + ");\n        }";
        if (Step != Direct && (Step.find_first_of("{}", 1) != Step.size() - 1 ||
            Step.find("Barrier") != std::string::npos ||
            Step.find("gl_") != std::string::npos || WritesOutput(Step) ||
            ReplaceAccess(Copy, Left + " = ", "") != 1 ||
            ReplaceAccess(Copy, " = " + Left + ";", "") != 1 ||
            ReplaceAccess(Copy, " = " + Right + ";", "") != 1 ||
            Copy.find(Shared) != std::string::npos ||
            Copy.find(Stride) != std::string::npos ||
            Copy.find(Lane) != std::string::npos))
        {
            return false;
        }
        Result = Header + "\n        [loop] for (int " + Lane + " = 0; " +
            Lane + " < " + Stride + "; ++" + Lane + ")\n        " + Step +
            "\n    }\n";
        Tail.erase(0, Last + 1 + Finish.size());
        return true;
    }

    inline bool Lower(
        std::string& Source,
        VkPipeline_T const& Pipeline,
        std::vector<uint8_t> const& Comparisons,
        bool AllowTree)
    {
        if (!Pipeline.Storage || Pipeline.ImageOutput || Pipeline.GlobalId ||
            !Pipeline.LocalId || Pipeline.LocalIndex)
        {
            return false;
        }
        uint32_t Threads = Pipeline.LocalSizeX * Pipeline.LocalSizeY *
            Pipeline.LocalSizeZ;
        std::string Entry = "void comp_main()\n{";
        auto Start = Source.find(Entry);
        if (Start == std::string::npos)
        {
            return false;
        }
        auto End = Close(Source, Start + Entry.size() - 1);
        if (End == std::string::npos)
        {
            return false;
        }
        std::string Head = Source.substr(0, Start);
        auto Body = Source.substr(Start + Entry.size(),
            End - Start - Entry.size());
        RemoveInactive(Body, Comparisons);
        std::string Local;
        std::string Shared;
        size_t Position;
        while ((Position = Head.find("groupshared ")) != std::string::npos)
        {
            auto Last = Head.find(';', Position);
            if (Last == std::string::npos)
            {
                return false;
            }
            auto Decl = Head.substr(Position + 12, Last - Position - 11);
            Head.erase(Position, Last - Position + 1);
            auto Name = Decl.find("YukariShared");
            auto Size = Decl.find('[');
            if (Name == std::string::npos || Size <= Name ||
                Size == std::string::npos || (Decl.substr(0, Name) != "float " &&
                    Decl.substr(0, Name) != "int " &&
                    Decl.substr(0, Name) != "uint ") ||
                Decl.substr(Size) != "[" + std::to_string(Threads) + "];")
            {
                return false;
            }
            if (Body.find(Decl.substr(Name, Size - Name) + "[") !=
                std::string::npos)
            {
                if (!Local.empty())
                {
                    return false;
                }
                Shared = Decl.substr(Name, Size - Name);
                Local = Decl;
            }
        }
        if (Local.empty() || Head.find("YukariShared") != std::string::npos ||
            Head.find("Barrier") != std::string::npos ||
            WritesOutput(Head) || Body.find("return") != std::string::npos)
        {
            return false;
        }
        // Replay only private calculations and immutable snapshot reads to
        // reconstruct each lane's locals after publishing the shared array.
        std::string Sync = "\n    GroupMemoryBarrierWithGroupSync();";
        auto Barrier = Body.find(Sync);
        auto Store = Body.find("\n    " + Shared + "[");
        if (Barrier == std::string::npos || Store >= Barrier ||
            Body.find(';', Store) != Barrier - 1)
        {
            return false;
        }
        auto Prefix = Body.substr(0, Store);
        auto Publish = Body.substr(Store, Barrier - Store);
        auto Tail = Body.substr(Barrier + Sync.size());
        if (Prefix.find("YukariShared") != std::string::npos ||
            Prefix.find("Barrier") != std::string::npos ||
            WritesOutput(Prefix) || WritesOutput(Publish) ||
            Publish.find("] = ") == std::string::npos ||
            Publish.find("YukariShared", 6) != std::string::npos)
        {
            return false;
        }
        std::string Tree;
        if (Tail.find("Barrier") != std::string::npos &&
            (Threads != Pipeline.LocalSizeX ||
                (!AllowTree && Tail.find(" = max(" + Shared + "[") ==
                    std::string::npos) ||
                !Reduce(Prefix, Shared, Tail, Threads, Tree)))
        {
            return false;
        }
        if (Tail.find("Barrier") != std::string::npos)
        {
            return false;
        }
        auto Width = std::to_string(Pipeline.LocalSizeX) + "u";
        auto Height = std::to_string(Pipeline.LocalSizeY) + "u";
        std::string Each = Threads == 1 ? "\n    { uint YukariIndex = 0u;" :
            "\n    [loop] for (uint YukariIndex = 0; YukariIndex < " +
                std::to_string(Threads) + "u; ++YukariIndex)\n    {";
        Each += "\n    gl_LocalInvocationID = uint3(YukariIndex % " + Width +
            ", YukariIndex / " + Width + " % " + Height + ", YukariIndex / (" +
            Width + " * " + Height + "));\n" + Prefix;
        Source = Head + Entry + "\n    " + Local + "\n    {" + Each + Publish +
            "\n    }\n    }" + Tree + "\n    {" + Each + Tail +
            "\n    }\n    }\n" + Source.substr(End);
        Trace("SM4 workgroup phases lanes=%u tree=%u", Threads,
            Tree.empty() ? 0u : 1u);
        return true;
    }
}
