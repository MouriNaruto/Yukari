/*
 * PROJECT:    Yukari
 * FILE:       OrderedGroups.h
 * PURPOSE:    GPU workgroup scheduling and storage forwarding for SM4
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "AtomicOrder.h"
#include "Resumable.h"

namespace Yukari::GroupPhases
{
    // A barrier can be inside a dynamically uniform selection. Save the
    // actual predicate rather than reloading its operands after the fence.
    // Do not split a loop or migrate an early exit into the scheduler.
    inline bool Partition(
        std::string const& Body,
        std::vector<std::string>& Parts,
        uint32_t Expected)
    {
        if (FindName(Body, "return") != std::string::npos)
        {
            return false;
        }
        Parts.emplace_back();
        std::vector<std::string> Blocks;
        std::string Open;
        std::string Last;
        uint32_t Serial = 0;
        for (size_t Start = 0; Start < Body.size();)
        {
            size_t End = Body.find('\n', Start);
            if (End == std::string::npos)
            {
                End = Body.size();
            }
            auto Line = Body.substr(Start, End - Start);
            Start = End + 1;
            auto At = Line.find_first_not_of(' ');
            if (At == std::string::npos)
            {
                continue;
            }
            auto Text = Line.substr(At);
            if (Text == "GroupMemoryBarrierWithGroupSync();" ||
                Text == "DeviceMemoryBarrierWithGroupSync();" ||
                Text == "AllMemoryBarrierWithGroupSync();")
            {
                std::string Next;
                for (auto const& Block : Blocks)
                {
                    if (Block.empty())
                    {
                        return false;
                    }
                    Parts.back() += "}\n";
                    Next += "if (" + Block + ")\n{\n";
                }
                Parts.push_back(std::move(Next));
                continue;
            }
            // Plain memory barriers do not reconverge invocations. The
            // serial worker forwards all stores directly to later loads.
            if (Text == "GroupMemoryBarrier();" ||
                Text == "DeviceMemoryBarrier();" ||
                Text == "AllMemoryBarrier();")
            {
                continue;
            }
            if (Text == "{")
            {
                Blocks.push_back(Open);
                Open.clear();
            }
            else if (Text == "}")
            {
                if (Blocks.empty())
                {
                    return false;
                }
                Last = Blocks.back();
                Blocks.pop_back();
            }
            else if (Text == "else" && !Last.empty())
            {
                Open = "!" + Last;
                Line = "if (" + Open + ")";
            }
            else if (!Text.compare(0, 4, "if (") && Text.back() == ')')
            {
                auto Begin = Body.find_first_not_of(" \n", Start);
                auto Finish = Close(Body, Begin);
                if (Finish == std::string::npos)
                {
                    return false;
                }
                auto Other = Body.find_first_not_of(" \n", Finish + 1);
                if (Other != std::string::npos &&
                    !Body.compare(Other, 5, "else\n"))
                {
                    Finish = Close(Body,
                        Body.find_first_not_of(" \n", Other + 5));
                    if (Finish == std::string::npos)
                    {
                        return false;
                    }
                }
                if (Body.find("WithGroupSync();", Begin) < Finish)
                {
                    Open = "YukariGate" + std::to_string(Serial++);
                    Parts.back() += "bool " + Open + " = " + Text.substr(3) +
                        ";\n";
                    Line = "if (" + Open + ")";
                }
            }
            Parts.back() += Line + "\n";
        }
        return Blocks.empty() && Parts.size() == Expected + 1u;
    }

    // A uniform outer loop with a final unconditional barrier does not
    // need a PC per lane. Transpose the loop and the lane sweep, leaving
    // each lane's actual control flow inside its phase. Keep the induction
    // variable read-only in the body, and take the limit only from a CB.
    inline std::string UniformLoop(std::string const& Head,
        std::string const& Body, uint32_t Barriers,
        std::vector<std::string>& Parts)
    {
        auto Begin = Body.find("\n    for (uint ");
        auto Open = Body.find("\n    {\n", Begin);
        if (!Barriers || Open == std::string::npos ||
            Body.find('\n', Begin + 1) != Open ||
            Body.find("Barrier") < Open || FindName(Body, "return") !=
                std::string::npos || FindName(Body, "break") !=
                std::string::npos || FindName(Body, "continue") !=
                std::string::npos)
        {
            return {};
        }
        auto End = Close(Body, Open + 5);
        auto For = Body.substr(Begin + 5, Open - Begin - 5);
        auto Name = For.substr(10, For.find(' ', 10) - 10);
        auto Start = "for (uint " + Name + " = 0u; " + Name + " < ";
        auto Next = For.rfind(';');
        if (End == std::string::npos || Body.rfind("Barrier") >= End ||
            !Identifier(Name) || For.compare(0, Start.size(), Start) ||
            Next == std::string::npos || Next <= Start.size())
        {
            return {};
        }
        auto Limit = For.substr(Start.size(), Next - Start.size());
        auto Add = "; " + Name + " += ";
        auto At = Next + Add.size();
        if (!Identifier(Limit) || Head.find("uint " + Limit +
            " : packoffset(") == std::string::npos ||
            FindName(Body, Limit) < Begin ||
            For.compare(Next, Add.size(), Add) ||
            At + 2 >= For.size() || For[At] == '0' ||
            For.find_first_not_of("0123456789", At) != For.size() - 2 ||
            For.substr(For.size() - 2) != "u)")
        {
            return {};
        }
        auto Inner = Body.substr(Open + 6, End - Open - 6);
        std::vector<std::string> Phases;
        if (!Partition(Inner, Phases, Barriers) || !Phases.back().empty())
        {
            return {};
        }
        // Literal one-trip loops require an explicit hint under strict
        // FXC. Avoid duplicating the consumer for larger literal bounds.
        for (auto& Code : Phases)
        {
            size_t I = 0;
            while ((I = Code.find("\n        for (uint ", I)) !=
                std::string::npos)
            {
                I += 9;
                auto V = Code.substr(I + 10, Code.find(' ', I + 10) - I - 10);
                auto Init = "for (uint " + V + " = 0u; " + V + " < ";
                auto Bound = I + Init.size();
                if (Identifier(V) && !Code.compare(I, Init.size(), Init))
                {
                    auto Stop = Code.find_first_not_of("0123456789", Bound);
                    auto Tail = "u; " + V + "++)\n";
                    if (Stop > Bound && Stop < Code.size() &&
                        !Code.compare(Stop, Tail.size(), Tail))
                    {
                        auto N = Code.substr(Bound, Stop - Bound);
                        Code.insert(I, N == "1" ? "[unroll] " : "[loop] ");
                    }
                }
            }
        }
        Phases.back() = Body.substr(End + 1);
        Phases.insert(Phases.begin(), Body.substr(0, Begin + 1));
        Parts.swap(Phases);
        return "[loop] for (uint YukariStep = 0u; YukariStep < " + Limit +
            "; YukariStep += " + For.substr(At) + "\n{\nconst uint " + Name +
            " = YukariStep;\n";
    }

    // A private value live across a cut belongs to the logical lane, not
    // the single physical worker. Preserve the generated type and updates.
    inline bool Spill(std::vector<std::string>& Parts, std::string& Locals,
        std::string const& Threads)
    {
        LaneState State;
        for (size_t I = 0; I + 1 < Parts.size(); ++I)
        {
            auto& Code = Parts[I];
            for (size_t Start = 0; Start < Code.size();)
            {
                Start = Code.find_first_not_of(" \n", Start);
                if (Start == std::string::npos)
                {
                    break;
                }
                auto End = Code.find('\n', Start);
                bool Live = false;
                if (State.Parse(Code, Start, End))
                {
                    for (size_t J = I + 1; J < Parts.size(); ++J)
                    {
                        Live |= State.FindReference(Parts[J]) !=
                            std::string::npos;
                    }
                }
                if (Live)
                {
                    if (!State.Move(Code, Start, Locals, Threads, true))
                    {
                        return false;
                    }
                    for (size_t J = I; J < Parts.size(); ++J)
                    {
                        State.Redirect(Parts[J], J == I ? Start : 0);
                    }
                }
                Start = Code.find('\n', Start) + 1;
            }
        }
        State.Report(Threads);
        return true;
    }

    // FXC cannot dynamically index an array l-value inside a struct in a
    // real SM4 loop. Split only complete member paths, preserving the leaf
    // types. Reject whole-object assignments and arrays of structures.
    inline bool SharedLeaves(std::string const& Head, std::string& Body,
        std::string const& Decl, std::string const& Parent,
        std::string& Locals, uint32_t Depth = 0)
    {
        auto Space = Decl.find(' ');
        auto Dimension = Decl.find('[');
        if (Space == std::string::npos || Space >= Dimension || Depth > 32)
        {
            return false;
        }
        auto Type = Decl.substr(0, Space);
        auto Name = Decl.substr(Space + 1, Dimension - (Space + 1));
        if (!Identifier(Type) || !Identifier(Name))
        {
            return false;
        }
        auto Path = Parent + Name;
        auto Structure = "struct " + Type + "\n{\n";
        auto Start = Head.find(Structure);
        if (Start != std::string::npos)
        {
            if (Dimension != std::string::npos)
            {
                return false;
            }
            Start += Structure.size();
            while ((Start = Head.find_first_not_of(" \n", Start)) !=
                std::string::npos && Head[Start] != '}')
            {
                auto End = Head.find(';', Start);
                if (End == std::string::npos || !SharedLeaves(Head, Body,
                    Head.substr(Start, End - Start), Path + ".", Locals,
                    Depth + 1))
                {
                    return false;
                }
                Start = End + 1;
            }
            return Start != std::string::npos &&
                FindName(Body, Path) == std::string::npos;
        }
        if (!Parent.empty())
        {
            Name = "YukariLeaf" + std::to_string(Locals.size());
            if (FindName(Body, Name) != std::string::npos)
            {
                return false;
            }
            size_t At = 0;
            while ((At = FindName(Body, Path, At)) != std::string::npos)
            {
                Body.replace(At, Path.size(), Name);
                At += Name.size();
            }
        }
        auto Dims = Dimension == std::string::npos ? "" :
            Decl.substr(Dimension);
        Locals += Type + " " + Name + Dims + " = (" + Type + Dims + ")0;\n";
        return true;
    }

    // Composite copies can expand to hundreds of scalar stores. Re-form a
    // counted loop only for consecutive literal addresses and corresponding
    // consecutive elements of one local array, with no intervening code.
    inline void CompactStores(std::string& Body)
    {
        size_t At = 0;
        std::string Call = ".Store(";
        while ((At = Body.find(Call, At)) != std::string::npos)
        {
            auto Begin = Body.rfind('\n', At);
            Begin = Begin == std::string::npos ? 0 : Begin + 1;
            At += Call.size();
            auto Prefix = Body.substr(Begin, At - Begin);
            auto Start = Prefix.find_first_not_of(' ');
            if (Prefix.compare(Start, 13, "YukariBinding"))
            {
                continue;
            }
            auto Comma = Body.find(", ", At);
            auto Index = Body.find("[0]", At);
            auto End = Body.find('\n', At);
            if (Comma >= Index || Index >= End || Comma - At > 9 ||
                Body.find_first_not_of("0123456789", At) != Comma)
            {
                continue;
            }
            auto Value = Body.substr(Comma + 2, Index - Comma - 2);
            bool Cast = !Value.compare(0, 5, "uint(");
            auto Suffix = Body.substr(Index + 3, End - Index - 3);
            if (Suffix != (Cast ? "));" : ");") ||
                !Identifier(Value.substr(Cast ? 5 : 0)))
            {
                continue;
            }
            auto Base = ::strtoul(Body.c_str() + At, nullptr, 10);
            uint32_t Count = 0;
            size_t Next = Begin;
            for (;;)
            {
                auto Line = Prefix + std::to_string(Base + Count * 4) + ", " +
                    Value + "[" + std::to_string(Count) + "]" + Suffix + "\n";
                if (Body.compare(Next, Line.size(), Line))
                {
                    break;
                }
                Next += Line.size();
                ++Count;
            }
            if (Count >= 4)
            {
                std::string Loop = "{\n[loop] for (uint YukariWord = 0u; "
                    "YukariWord < " + std::to_string(Count) +
                    "u; ++YukariWord)\n{\n" + Prefix + std::to_string(Base) +
                    "u + 4u * YukariWord, " + Value + "[YukariWord]" +
                    Suffix + "\n}\n}\n";
                Body.replace(Begin, Next - Begin, Loop);
                At = Begin + Loop.size();
            }
        }
    }

    // Read-only loops do not increase the journal's worst-case size. A
    // store on a back edge needs an independent bound before it may count
    // as a single store. Cross emits braces even for single statements.
    inline bool RepeatedStore(std::string const& Body, std::string const& Name)
    {
        for (auto Word : { "for", "while", "do" })
        {
            for (size_t I = 0; (I = FindName(Body, Word, I)) !=
                std::string::npos; ++I)
            {
                if (I >= 2 && !Body.compare(I - 2, 2, "} "))
                {
                    continue;
                }
                auto End = Close(Body, Body.find('{', I));
                if (End == std::string::npos || Body.find(Name, I) < End)
                {
                    return true;
                }
            }
        }
        return false;
    }

    inline bool LoopFeedback(std::string const& Body, uint32_t Count)
    {
        for (uint32_t I = 0; I < Count; ++I)
        {
            auto Name = "YukariBinding" + std::to_string(I);
            auto Write = Name + ".Store";
            if (Body.find(Name + ".Load") != std::string::npos &&
                Body.find(Write) != std::string::npos &&
                RepeatedStore(Body, Write))
            {
                return true;
            }
        }
        return false;
    }

    // For non-repeated stores, a direct return from any enclosing if
    // skips all later reads outside that arm. Require the exact braced
    // Cross form and no intervening read or transfer of control.
    inline bool ReturnsBeforeRead(std::string const& Source, size_t Main,
        std::string const& Store, std::string const& Load)
    {
        auto Last = Source.rfind(Load);
        auto End = Source.find("\n}\n", Main);
        if (End == std::string::npos || Last >= End)
        {
            return false;
        }
        size_t Start = Main;
        while ((Start = Source.find(Store, Start)) < Last)
        {
            auto Stop = Source.find(';', Start);
            if (Stop >= End)
            {
                return false;
            }
            if (Stop > Last)
            {
                break;
            }
            auto Next = Source.find(Load, Stop);
            auto Open = Start;
            for (;;)
            {
                Open = Source.rfind('{', Open - 1);
                if (Open == std::string::npos || Open <= Main)
                {
                    return false;
                }
                auto Arm = Close(Source, Open);
                if (Arm <= Stop || Arm >= End || Next < Arm)
                {
                    continue;
                }
                auto Line = Source.rfind('\n', Open);
                auto Branch = Source.rfind('\n', Line - 1);
                if (Branch >= Line || Branch < Main)
                {
                    return false;
                }
                std::string Pad(Open - Line - 1, ' ');
                auto Test = Pad + "if (";
                auto Tail = "\n" + Pad + "    return;\n" + Pad;
                if (!Source.compare(Branch + 1, Test.size(), Test) &&
                    Arm >= Tail.size() && !Source.compare(Arm - Tail.size(),
                        Tail.size(), Tail) && FindName(Source, "break",
                            Stop) >= Arm &&
                    FindName(Source, "continue", Stop) >= Arm)
                {
                    Start = Arm + 1;
                    break;
                }
            }
        }
        return true;
    }

    // Prove that every store to a secondary output is guarded by equality
    // against the same unsigned push constant. Only direct, top-level
    // braced tests and the pinned Cross b13 packing qualify. A zero mask
    // is unknown, never proof of an unreachable writer.
    inline VkPipeline_T::StoreGuard Guard(std::string const& Head,
        std::string const& Body, std::string const& Store)
    {
        auto Block = Head.find(" : register(b13)\n{\n");
        auto End = Head.find("\n};", Block);
        if (End == std::string::npos)
        {
            return {};
        }
        VkPipeline_T::StoreGuard Result;
        std::string Field;
        std::string Test = "\n    if (";
        for (auto At = Body.find(Store); At != std::string::npos;)
        {
            auto Start = Body.rfind(Test, At);
            if (Start == std::string::npos)
            {
                return {};
            }
            Start += Test.size();
            auto Equal = Body.find(" == ", Start);
            auto Open = Body.find("u)\n    {\n", Start);
            if (Open >= At || Equal >= Open || Open - Equal <= 4)
            {
                return {};
            }
            auto Arm = Close(Body, Open + 7);
            if (Arm <= At || Arm == std::string::npos)
            {
                return {};
            }
            auto Name = Body.substr(Start, Equal - Start);
            auto Digits = Body.substr(Equal + 4, Open - Equal - 4);
            if (!Identifier(Name) || Digits.empty() || Digits.size() > 2 ||
                Digits.find_first_not_of("0123456789") != std::string::npos ||
                (Digits.size() == 2 && Digits[0] == '0'))
            {
                return {};
            }
            auto Value = ::strtoul(Digits.c_str(), nullptr, 10);
            if (Value >= 32 || (!Field.empty() && Name != Field))
            {
                return {};
            }
            Field = Name;
            Result.Values |= 1u << Value;
            At = Body.find(Store, At + Store.size());
        }
        // Exclude locally shadowed names. All uses in the function must
        // be reads in comparisons, not declarations, writes or arguments.
        auto Compare = Field + " == ";
        for (size_t I = 0; (I = FindName(Body, Field, I)) !=
            std::string::npos; I += Field.size())
        {
            if (Body.compare(I, Compare.size(), Compare))
            {
                return {};
            }
        }
        for (uint32_t I = 0; I < PushBytes / 4; ++I)
        {
            auto Name = "\n    uint " + Field + " : packoffset(c" +
                std::to_string(I / 4);
            if (I % 4)
            {
                Name += '.';
                Name += "xyzw"[I % 4];
            }
            if (Head.find(Name + ");\n", Block) < End)
            {
                Result.Offset = I * 4;
                return Result;
            }
        }
        return {};
    }

    // Independent SSBOs can name the same input through two descriptors.
    // Match LowerBufferAccess's compact input and writer numbering. Only
    // allow aliases when all reads precede the first store on every path;
    // the arguments of a store are evaluated before the write itself.
    inline void SnapshotOrder(
        std::string const& Source,
        uint32_t Count,
        VkPipeline_T& Pipeline,
        bool SeparateSweeps = false)
    {
        auto Main = Source.find("void comp_main()\n{");
        if (Main == std::string::npos || Pipeline.InputCount ||
            Source.find(".Interlocked") != std::string::npos)
        {
            return;
        }
        uint32_t Input = 0;
        for (uint32_t N = 0; N < Count; ++N)
        {
            auto Name = "YukariBinding" + std::to_string(N);
            auto Read = Source.rfind(Name + ".Load");
            if (Read == std::string::npos &&
                Source.find(Name + ".GetDimensions") == std::string::npos)
            {
                continue;
            }
            auto& Mask = Pipeline.SnapshotWriters[Input++];
            if (Source.find(Name + ".Load") < Main)
            {
                continue;
            }
            uint32_t Bit = 1;
            for (uint32_t I = 0; I < Count; ++I)
            {
                auto Store = "YukariBinding" + std::to_string(I) + ".Store";
                auto Write = Source.find(Store);
                if (Write == std::string::npos)
                {
                    continue;
                }
                auto End = Source.find(';', Write);
                if (Write > Main && End != std::string::npos &&
                    (SeparateSweeps || !RepeatedStore(Source, Store)) &&
                    (Read == std::string::npos || Read < End ||
                        ReturnsBeforeRead(Source, Main, Store, Name + ".Load")))
                {
                    Mask |= Bit;
                }
                Bit <<= 1;
            }
        }
    }

    // Bound a strided loop. Only unsigned literal limits and positive,
    // fixed steps are eligible. The body may copy or add the induction
    // variable, but not change it or pass it to a helper.
    inline uint32_t TripCount(std::string const& Body, std::string const& Head,
        size_t Begin, size_t Open, size_t End,
        spirv_cross::CompilerHLSL& Compiler)
    {
        if (Body.compare(Begin, 10, "for (uint "))
        {
            return 0;
        }
        auto Header = Body.substr(Begin + 10, Open - Begin - 10);
        auto Equal = Header.find(" = ");
        auto Test = Header.find(';');
        auto Name = Header.substr(0, Equal);
        auto Check = "; " + Name + " < ";
        auto Step = "; " + Name + " += ";
        auto Last = Header.rfind(';');
        auto Right = Header.find(')');
        if (Equal >= Test || Test >= Last || Last >= Right ||
            Right == std::string::npos || !Identifier(Name) ||
            Header.compare(Test, Check.size(), Check) ||
            Header.compare(Last, Step.size(), Step))
        {
            return 0;
        }
        auto First = Test + Check.size();
        if (Last <= First + 1 || Last - First > 10 ||
            Header[Last - 1] != 'u' ||
            Header.find_first_not_of("0123456789", First) != Last - 1)
        {
            return 0;
        }
        auto Limit = ::strtoul(Header.c_str() + First, nullptr, 10);
        auto Start = Last + Step.size();
        auto Add = Header.substr(Start, Right - Start);
        uint32_t Stride = 0;
        if (Add.size() >= 2 && Add.size() <= 10 && Add.back() == 'u' &&
            Add.find_first_not_of("0123456789") == Add.size() - 1)
        {
            Stride = ::strtoul(Add.c_str(), nullptr, 10);
        }
        else if (Identifier(Add))
        {
            for (auto const& Spec : Compiler.get_specialization_constants())
            {
                auto Global = "static const uint " + Add + " = "
                    "SPIRV_CROSS_CONSTANT_ID_" +
                    std::to_string(Spec.constant_id) + ";";
                if (Head.find(Global) != std::string::npos &&
                    Compiler.get_name(Spec.id) == Add)
                {
                    Stride = Compiler.get_constant(Spec.id).scalar();
                }
            }
        }
        if (!Limit || !Stride || Stride > UINT32_MAX - Limit)
        {
            return 0;
        }
        for (auto At = Open; (At = FindName(Body, Name, At)) < End;)
        {
            if (At < 3 || (Body.compare(At - 3, 3, " + ") &&
                Body.compare(At - 3, 3, " = ")) ||
                Body[At + Name.size()] != ';')
            {
                return 0;
            }
            At += Name.size();
        }
        return (Limit + Stride - 1) / Stride;
    }

    // Take the largest bound across sibling loops, then charge it to
    // every store. Nested loops would require a product, not a maximum.
    inline uint32_t StoreTrips(std::string const& Body, std::string const& Head,
        std::string const& Store, spirv_cross::CompilerHLSL& Compiler)
    {
        uint32_t Trips = 0;
        if (RepeatedStore(Body, Store) &&
            FindName(Body, "do") == std::string::npos &&
            FindName(Body, "while") == std::string::npos)
        {
            for (size_t At = 0; (At = FindName(Body, "for", At)) !=
                std::string::npos; ++At)
            {
                auto Open = Body.find('{', At);
                auto End = Close(Body, Open);
                if (End == std::string::npos)
                {
                    return 0;
                }
                auto Write = Body.find(Store, At);
                if (Write < End)
                {
                    auto Bound = TripCount(Body, Head, At, Open, End, Compiler);
                    if (!Bound || Write < Open || RepeatedStore(
                        Body.substr(Open, End - Open), Store))
                    {
                        return 0;
                    }
                    Trips = std::max(Trips, Bound);
                }
            }
        }
        return Trips;
    }

    // A sparse, private word journal supports arbitrary storage offsets.
    // Its capacity counts both sides of every selection, every component
    // and all logical invocations. Reject unbounded repeated publication.
    // A batch always ends at a group boundary. The next batch starts from
    // the completed GPU output, never the original dispatch snapshot.
    inline bool ForwardStorage(
        std::string& Body,
        std::string& Helpers,
        std::string& Flush,
        uint32_t Count,
        uint32_t Threads,
        VkPipeline_T& Pipeline,
        uint32_t Trips)
    {
        bool Multiple = MultipleWriters(Body, Count);
        // Reserve space for the union of the feedback outputs. The size
        // counts actual uint2 slots in the generated SM4 temporary array.
        uint32_t Limit = Multiple || Pipeline.WordImages ? 2048u : 1024u;
        static_assert(MaxStorageBytes <= (1u << 29));
        static_assert(StorageSlots < 32);
        static_assert(BindingCount < 16);
        auto TagShift = Pipeline.HalfFeedback ? 28u : 27u;
        auto Mask = (1u << TagShift) - 1u;
        if (Pipeline.PartitionJournal)
        {
            // Estimate a contiguous slice in whole rows of lanes. The
            // estimate grants no access: check every mutable load and
            // store, including the last component of each vector.
            Helpers += "static const uint YukariRowWords = " +
                std::to_string(Threads) + R"(u;
uint YukariGroupIndex()
{
    return YukariPhysicalGroup.x + YukariCounts.x * YukariPhysicalGroup.y;
}
void YukariCheckSlice(
    uint Address,
    uint Bytes,
    uint Width)
{
    if (YukariSpecBits[1].x != 0u)
    {
        uint Words = (Bytes >> 2) / YukariCounts.x / YukariCounts.y;
        uint Rows = Words / YukariRowWords;
        uint Span = Rows != 0u ? Rows * YukariRowWords : Words;
        uint Relative = (Address >> 2) - YukariGroupIndex() * Span;
        if (Relative >= Span || Width > Span - Relative)
        {
            YukariOverflow = true;
        }
    }
}
)";
        }
        uint32_t Stores = 0;
        for (uint32_t I = 0; I < Count; ++I)
        {
            auto Id = std::to_string(I);
            auto Name = "YukariBinding" + Id;
            if (Body.find(Name + ".Store") == std::string::npos ||
                Body.find(Name + ".Load") == std::string::npos)
            {
                continue;
            }
            // Halfword keys need one extra address bit. Keep an unused
            // tag for the empty sentinel and never alias an image slot.
            if (I >= (UINT32_MAX >> TagShift))
            {
                return false;
            }
            bool Half = (Pipeline.HalfFeedback & (1u << I)) != 0;
            std::string Key = Half ? "A" : "(A >> 2)";
            bool Loop = RepeatedStore(Body, Name + ".Store");
            auto Repeats = Loop ? Trips : 1u;
            if (!Repeats || Repeats > Limit / Threads)
            {
                // Each pass reconstructs the same tagged word set. Check
                // all passes for overflow before publishing any of them.
                Pipeline.SparseJournal = !Pipeline.CheckpointWords &&
                    (!Multiple || !Pipeline.WordImages);
                if (Pipeline.WordImages && !Pipeline.SparseJournal)
                {
                    return false;
                }
                // There is at most one live key per read/write word. Each
                // masked pass rebuilds the entire journal, including stores
                // destined for other passes. Bound their union at dispatch.
                Pipeline.JournalBytes = Limit * sizeof(uint32_t);
            }
            auto Read = "YukariFetch" + Id;
            auto Write = "YukariSave" + Id;
            auto Tag = std::to_string(I << TagShift) + "u";
            for (uint32_t K = 1; K <= (Half ? 1u : 4u); ++K)
            {
                std::string Width = K == 1 ? "" : std::to_string(K);
                std::string Check;
                if (Pipeline.PartitionJournal)
                {
                    Check = "YukariCheckSlice(A, Bytes, " +
                        std::to_string(K) + "u);\n";
                }
                auto Uses = ReplaceAccess(Body, Name + ".Store" + Width + "(",
                    Write + Width + "(");
                if (Uses)
                {
                    if (!Pipeline.JournalBytes)
                    {
                        if (Uses > (Limit / Threads - Stores) / (K * Repeats))
                        {
                            // A mixed block can write several halfwords per
                            // invocation. Count distinct keys at run time.
                            if (!Pipeline.HalfFeedback || Pipeline.WordImages ||
                                Pipeline.CheckpointWords)
                            {
                                return false;
                            }
                            Pipeline.SparseJournal = true;
                            Pipeline.JournalBytes = Limit * sizeof(uint32_t);
                        }
                        else
                        {
                            Stores += Uses * K * Repeats;
                        }
                    }
                    // Filter before combining offset and binding tag. An
                    // out-of-range address must not hit another descriptor
                    // or become visible to a later volatile load.
                    Helpers += "void " + Write + Width + "(uint A, uint" +
                        Width + " V)\n{\nuint Bytes; " + Name +
                        ".GetDimensions(Bytes);\nif (A >= Bytes) return;\n" +
                        Check;
                    for (uint32_t J = 0; J < K; ++J)
                    {
                        auto Index = std::to_string(J);
                        if (J)
                        {
                            Helpers += "if (A + " + std::to_string(J * 4) +
                                "u >= Bytes) return;\n";
                        }
                        auto Value = K == 1 ? "V" : "V[" + Index + "]";
                        Helpers += "YukariPublish(" + Tag + " + " + Key +
                            " + " + Index + "u, " + Value + ");\n";
                    }
                    Helpers += "}\n";
                }
                if (ReplaceAccess(Body, Name + ".Load" + Width + "(",
                    Read + Width + "("))
                {
                    Helpers += "uint" + Width + " " + Read + Width +
                        "(uint A)\n{\nuint Bytes; " + Name +
                        ".GetDimensions(Bytes);\nif (A >= Bytes) return 0u;\n" +
                        Check + "return uint" + Width + "(";
                    for (uint32_t J = 0; J < K; ++J)
                    {
                        if (J)
                        {
                            Helpers += ", A + " + std::to_string(J * 4) +
                                "u >= Bytes ? 0u : ";
                        }
                        Helpers += "YukariObserve(" + Tag + " + " + Key +
                            " + " + std::to_string(J) + "u, " + Name +
                            ".Load(A + " + std::to_string(J * 4) + "u))";
                    }
                    Helpers += ");\n}\n";
                }
            }
            if (Body.find(Name + ".Store") != std::string::npos ||
                Body.find(Name + ".Load") != std::string::npos)
            {
                return false;
            }
            Flush += "if ((Item.x >> " + std::to_string(TagShift) +
                ") == " + Id + "u)\n{\n" + Name + ".Store((Item.x & " +
                std::to_string(Mask) + "u)" + (Half ? "" : " * 4u") +
                ", Item.y);\n}\n";
        }
        // Avoid reserving and clearing a full journal for small groups.
        uint32_t Capacity = Pipeline.JournalBytes ? Limit : 128;
        while (Capacity < Threads * (Stores ? Stores : 1))
        {
            Capacity *= 2;
        }
        Pipeline.OrderedBatch = Capacity / Threads / (Stores ? Stores : 1);
        Pipeline.BufferInfo = true;
        if (Pipeline.JournalBytes)
        {
            Pipeline.OrderedBatch = 1;
        }
        if (Stores || Pipeline.JournalBytes)
        {
            // Linear probing with no deletion. Zero is empty, so encode
            // (descriptor, word) + 1. Unused slots decode outside all tags.
            Helpers.insert(0, "#define YUKARI_WORDS " +
                std::to_string(Capacity) + R"(
static uint2 YukariWords[YUKARI_WORDS] = (uint2[YUKARI_WORDS])0;
static bool YukariOverflow = false;
uint YukariFind(uint Key)
{
    uint Index = (Key ^ (Key >> 16u)) & (YUKARI_WORDS - 1u);
    [loop] for (uint N = 0u; N < YUKARI_WORDS; ++N)
    {
        uint Tag = YukariWords[Index].x;
        // FXC can drop the empty-slot test from a disjunction on an
        // indexed temporary. The unsigned minimum is zero on either hit.
        if (min(Tag, Tag ^ (Key + 1u)) == 0u) break;
        Index = (Index + 1u) & (YUKARI_WORDS - 1u);
    }
    return Index;
}
uint YukariObserve(uint Key, uint Initial)
{
    uint2 Item = YukariWords[YukariFind(Key)];
    return Item.x == Key + 1u ? Item.y : Initial;
}
void YukariPublish(uint Key, uint Bits)
{
    uint Index = YukariFind(Key);
#ifdef YUKARI_SPARSE
    uint Tag = YukariWords[Index].x;
    if (min(Tag, Tag ^ (Key + 1u)) != 0u)
    {
        YukariOverflow = true;
        return;
    }
#endif
    YukariWords[Index] = uint2(Key + 1u, Bits);
}
)");
            Flush = "[loop] for (uint K = 0u; K < YUKARI_WORDS; ++K)\n{\n"
                "uint2 Item = YukariWords[K];\n--Item.x;\n" + Flush + "}\n";
            if (Pipeline.SparseJournal)
            {
                Helpers.insert(0, "#define YUKARI_SPARSE\n");
                // A rejected group must not race the owner of any word.
                Flush = "if (YukariOverflow)\n{\nYukariRejectJournal();\n"
                    "return;\n}\n" + Flush;
            }
        }
        return true;
    }

    // A producer written in the prefix and only read by a trailing loop
    // needs no bounded journal. Replay the prefix for private state but
    // bind the completed producer as input to every consuming pass. This
    // requires an unconditional cut outside all loops and selections.
    inline bool SplitProducer(std::string& Body, std::string const& Name,
        uint32_t Mask)
    {
        auto Read = Body.find(Name + ".Load");
        auto Write = Body.rfind(Name + ".Store");
        if (Write >= Read || Read == std::string::npos)
        {
            return false;
        }
        auto Cut = Body.rfind("\n    for (", Read);
        if (Cut == std::string::npos || Cut <= Write ||
            Body.find("Barrier", Cut) != std::string::npos ||
            Body.find(".Store", Cut) == std::string::npos)
        {
            return false;
        }
        uint32_t Depth = 0;
        for (size_t At = 0; At < Cut; ++At)
        {
            Depth += Body[At] == '{';
            Depth -= Body[At] == '}';
        }
        auto End = Close(Body, Body.find('{', Cut));
        if (Depth || End == std::string::npos || End <= Read)
        {
            return false;
        }
        // Do not execute a dependent read from the original input during
        // the producer pass. All its stores precede this loop.
        Body.insert(Cut, "\n    if ((YukariOutputMask & " +
            std::to_string(Mask) + "u) == 0u)\n    {");
        Body += "\n    }";
        return true;
    }

    // A repeated store need not be recurrent. Prefer publishing a whole
    // prefix once to imposing a journal limit on a one-way dependency.
    // Do not modify the body until all writers have been checked.
    inline bool PlanOutputs(std::string const& Source, size_t Main,
        std::string const& Head, std::string& Body, uint32_t Count,
        VkPipeline_T& Pipeline, AtomicOrder const& Order, uint32_t& Producer)
    {
        std::string Publish;
        uint32_t Writers = 0;
        uint32_t Candidate = 0;
        for (uint32_t I = 0; I < Count; ++I)
        {
            auto Name = "YukariBinding" + std::to_string(I);
            auto Store = Name + ".Store";
            auto Write = Body.find(Store);
            if (Write == std::string::npos)
            {
                continue;
            }
            if (Writers && Pipeline.ComputePush && !Pipeline.WordImages)
            {
                Pipeline.Guards[Writers] = Guard(Head, Body, Store);
            }
            auto Bit = 1u << Writers++;
            auto Load = Name + ".Load";
            auto Read = Body.rfind(Load);
            if (Read == std::string::npos || (!RepeatedStore(Body, Store) &&
                (Read < Write || ReturnsBeforeRead(Source, Main, Store, Load))))
            {
                continue;
            }
            if (Candidate || Pipeline.WordImages || Order.Shared)
            {
                return false;
            }
            Candidate = Bit;
            Publish = Name;
        }
        if (Candidate && (Writers < 2 ||
            !SplitProducer(Body, Publish, Candidate)))
        {
            return false;
        }
        Producer = Candidate;
        return true;
    }

    // A top-level collective ends a lane sweep. With no fences, atomics
    // or shared storage, groups cannot order one another's storage accesses.
    // They may all finish the read sweep before any group starts writing.
    // Loops on either side are safe, but not a loop around the collective.
    inline bool SeparateSweeps(
        std::string const& Source,
        size_t Begin,
        size_t End,
        SubgroupProgram const& Waves)
    {
        auto Read = Source.rfind(".Load");
        auto Write = Source.find(".Store");
        if (Read >= Write || Write >= End ||
            Source.find(".Load") < Begin || Source.rfind(".Store") >= End)
        {
            return false;
        }
        for (auto At = Begin; At < Write;)
        {
            auto Stop = Source.find_first_of("{\n", At);
            if (Stop < Write && Source[Stop] == '{')
            {
                Stop = Close(Source, Stop);
            }
            else if (At > Read && Stop < Write &&
                Waves.Sites.count(Source.substr(At, Stop - At)))
            {
                return true;
            }
            if (Stop == std::string::npos)
            {
                return false;
            }
            At = Source.find_first_not_of(" \t\r\n", Stop + 1);
        }
        return false;
    }

    inline bool Schedule(std::string& Source, VkPipeline_T& Pipeline,
        AtomicOrder const& Order, uint32_t Count,
        spirv_cross::CompilerHLSL* Compiler = nullptr,
        SubgroupProgram const* Waves = nullptr)
    {
        std::string Main = "void comp_main()\n{\n";
        auto Begin = Source.find(Main);
        auto End = Source.find("\n}\n", Begin);
        if (!Order.Eligible || Begin == std::string::npos ||
            End == std::string::npos || !Count || Pipeline.ImageOutput)
        {
            return false;
        }
        std::string Head = Source.substr(0, Begin);
        Begin += Main.size();
        std::string Body = Source.substr(Begin, End - Begin);
        // A helper outside comp_main cannot observe the lane journal. Only
        // immutable snapshots may be read here. Aliased descriptor elements
        // have already been folded to a single byte-address buffer name.
        for (uint32_t I = 0; I < Count; ++I)
        {
            auto Name = "YukariBinding" + std::to_string(I);
            if (Head.find(Name + ".Store") != std::string::npos ||
                (Head.find(Name + ".Load") != std::string::npos &&
                    Body.find(Name + ".Store") != std::string::npos))
            {
                return false;
            }
        }
        ReplaceAccess(Head, "globallycoherent RWByteAddressBuffer ",
            "RWByteAddressBuffer ");
        std::string Locals;
        std::string Helpers = "static uint3 YukariPhysicalGroup;\n";
        std::string Flush;
        std::string Entry = Main;
        std::string Finish;
        uint32_t Producer = 0;
        uint32_t Size = Pipeline.LocalSizeX * Pipeline.LocalSizeY *
            Pipeline.LocalSizeZ;
        auto Threads = std::to_string(Size);
        if (Order.Private)
        {
            // Move private globals into the logical invocation. Cross emits
            // a literal initializer even for undefined private state here.
            std::string Initial;
            size_t At = 0;
            while ((At = Head.find("static ", At)) != std::string::npos)
            {
                auto Stop = Head.find(';', At);
                if (Stop == std::string::npos)
                {
                    return false;
                }
                if (!Head.compare(At, 13, "static const ") ||
                    Head.find(" = ", At) >= Stop)
                {
                    At = Stop + 1;
                    continue;
                }
                Initial += Head.substr(At + 7, Stop - At - 6) + "\n";
                Head.erase(At, Stop - At + 1);
            }
            Body.insert(0, Initial);
        }
        bool Forward = Order.Storage || Order.Images || Order.BufferFence ||
            Pipeline.HalfFeedback;
        if (!Forward && PlanOutputs(Source, Begin - Main.size(), Head,
            Body, Count, Pipeline, Order, Producer))
        {
            if (Waves && !Waves->Parallel && Size <= SubgroupWidth &&
                Count > 1 && !Pipeline.WordImages && !Order.Workgroup &&
                !Order.Shared && !Order.Barriers && !Producer &&
                !MultipleWriters(Body, Count) &&
                SeparateSweeps(Source, Begin, End, *Waves))
            {
                SnapshotOrder(Source, Count, Pipeline, true);
            }
            Entry += "uint3 Group = YukariPhysicalGroup;\n";
        }
        else
        {
            bool Feedback = Compiler && !Pipeline.WordImages &&
                LoopFeedback(Body, Count);
            if (!Forward && !Feedback)
            {
                return false;
            }
            uint32_t Trips = 0;
            if (Feedback && !MultipleWriters(Body, Count))
            {
                for (uint32_t I = 0; I < Count; ++I)
                {
                    auto Name = "YukariBinding" + std::to_string(I);
                    if (Body.find(Name + ".Load") != std::string::npos &&
                        Body.find(Name + ".Store") != std::string::npos)
                    {
                        Trips = StoreTrips(Body, Head, Name + ".Store",
                            *Compiler);
                    }
                }
            }
            // Only journaled writes can be withheld until the group has
            // proved ownership. Exclude storage synchronization, aliases
            // through other resource types and untracked write-only slots.
            if (Feedback &&
                !Forward &&
                !Order.Shared &&
                !Order.Private &&
                !Pipeline.SampleCount &&
                !Pipeline.UniformCount &&
                (Waves || MultipleWriters(Body, Count)))
            {
                Pipeline.PartitionJournal = true;
                for (uint32_t I = 0; I < Count; ++I)
                {
                    auto Name = "YukariBinding" + std::to_string(I);
                    if (Body.find(Name + ".Store") != std::string::npos &&
                        Body.find(Name + ".Load") == std::string::npos)
                    {
                        Pipeline.PartitionJournal = false;
                        break;
                    }
                }
            }
            if (!ForwardStorage(Body, Helpers, Flush, Count,
                Size, Pipeline, Trips))
            {
                return false;
            }
            if (Pipeline.JournalBytes)
            {
                Trace("SM4 journal span limit=%u", Pipeline.JournalBytes);
            }
            else if (Trips)
            {
                Trace("SM4 journal trips=%u lanes=%u", Trips, Size);
            }
            Entry += R"(
    uint3 YukariCursor = YukariSpecBits[0].xyz;
    [loop] for (uint Batch = 0u; Batch < YukariSpecBits[0].w; ++Batch)
    {
        uint3 Group = YukariPhysicalGroup + YukariCursor;
)";
            Finish = R"(
        if (++YukariCursor.x == YukariCounts.x)
        {
            YukariCursor.x = 0u;
            if (++YukariCursor.y == YukariCounts.y)
            {
                YukariCursor.y = 0u;
                ++YukariCursor.z;
            }
        }
    }
)";
        }
        std::unordered_set<std::string> Banks;
        PhaseStorage Storage;
        if (Pipeline.CheckpointWords && (!Waves || Producer ||
            Pipeline.OrderedBatch || MultipleWriters(Body, Count) ||
            Size % SubgroupWidth || Pipeline.WordImages))
        {
            return false;
        }
        std::string Shared = "groupshared ";
        for (auto At = Head.find(Shared); At != std::string::npos;
            At = Head.find(Shared))
        {
            auto Stop = Head.find(';', At);
            if (Stop == std::string::npos)
            {
                return false;
            }
            At += Shared.size();
            auto Decl = Head.substr(At, Stop - At);
            if (Pipeline.CheckpointWords ? !Storage.Declare(Decl) :
                !SharedLeaves(Head, Body, Decl, "", Locals))
            {
                return false;
            }
            auto Left = Decl.find('[');
            if (!Order.Shared && !Pipeline.OrderedBatch &&
                Left != std::string::npos)
            {
                auto BeginName = Decl.find(' ') + 1;
                Banks.insert(Decl.substr(BeginName, Left - BeginName));
            }
            Head.erase(At - Shared.size(), Stop + 1 - At + Shared.size());
        }
        if (!Pipeline.OrderedBatch)
        {
            CompactStores(Body);
        }
        std::vector<std::string> Parts;
        std::string Loop;
        if (!Waves && Pipeline.HalfPairs && Size > 1 &&
            !Pipeline.OrderedBatch && !Producer && !Order.Shared &&
            !Order.BufferFence)
        {
            Loop = UniformLoop(Head, Body, Order.Barriers, Parts);
        }
        bool SingleBank = Order.Workgroup && Order.BufferFence &&
            !Order.Shared && !Order.Storage && !Order.Images;
        if (!Waves && Size == 1 && (SingleBank ||
            (!Pipeline.OrderedBatch && Order.Loop)) &&
            FindName(Body, "return") == std::string::npos)
        {
            // One lane needs no spill across a workgroup rendezvous. Keep
            // nested control flow intact. For fenced storage the journal
            // above still forwards writes and publishes the completed batch.
            uint32_t Barriers = 0;
            for (std::string Kind : { "Group", "Device", "All" })
            {
                auto Call = Kind + "MemoryBarrier";
                Barriers += ReplaceAccess(Body, Call + "WithGroupSync();", "");
                ReplaceAccess(Body, Call + "();", "");
            }
            if (Barriers != Order.Barriers)
            {
                return false;
            }
            Entry += Locals + "uint Vertex = 0u;\n" + LaneIds(Pipeline) + Body;
            Trace("SM4 single lane barriers=%u", Barriers);
        }
        else if (Waves || (Loop.empty() &&
            !Partition(Body, Parts, Order.Barriers)))
        {
            Parts.clear();
            Entry += Locals;
            if (!Resumable().Lower(
                Body,
                Pipeline,
                Threads,
                Order.Barriers,
                Entry,
                std::move(Banks),
                Waves,
                !Order.Workgroup &&
                    !Order.Barriers &&
                    !Order.BufferFence &&
                    !Order.Storage &&
                    !Order.Images &&
                    !Pipeline.OrderedBatch &&
                    !Producer,
                Storage,
                Head))
            {
                return false;
            }
        }
        else
        {
            if (!Spill(Parts, Locals, Threads))
            {
                return false;
            }
            Entry += Locals;
        }
        for (size_t Index = 0; Index < Parts.size(); ++Index)
        {
            if (!Loop.empty() && Index == 1)
            {
                Trace("SM4 uniform loop phases=%u lanes=%u", Order.Barriers,
                    Size);
                Entry += Loop;
            }
            if (!Loop.empty() && Index + 1 == Parts.size())
            {
                Entry += "}\n";
            }
            Entry += "{\n";
            if (Size > 1)
            {
                Entry += LaneState::SweepLoop(Pipeline, Size);
            }
            else
            {
                Entry += "{\nuint Vertex = 0u;\n";
            }
            Entry += LaneIds(Pipeline) + Parts[Index] + "}\n}\n";
        }
        if (Pipeline.SubgroupWorkers > 1)
        {
            Helpers += "static uint YukariSubgroupBase;\n";
        }
        Source = Head + Helpers + Entry + Finish + Flush + Source.substr(End);
        Pipeline.Ordered = true;
        Pipeline.ProducerMask = Producer;
        Pipeline.GroupPhases = true;
        Pipeline.CanStripe = false;
        Trace("SM4 ordered sharedAtomics=%u bufferAtomics=%u "
            "imageAtomics=%u barriers=%u storageFence=%u lanes=%u batch=%u",
            Order.Shared, Order.Storage, Order.Images, Order.Barriers,
            Order.BufferFence ? 1u : 0u, Size, Pipeline.OrderedBatch);
        return true;
    }
}
