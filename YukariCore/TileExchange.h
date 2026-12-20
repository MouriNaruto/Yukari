/*
 * PROJECT:    Yukari
 * FILE:       TileExchange.h
 * PURPOSE:    Forward immutable workgroup tile publications to SM4 readers
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "GroupPhases.h"

namespace Yukari::GroupPhases
{
    // A square workgroup publishes a row along X and a column along Y.
    // At step i, lane (x,y) consumes values from (i,y) and (x,i). For a
    // striped publication, four lanes each publish one entire strip instead.
    // Reconstruct exactly these producers from immutable GPU snapshots. The
    // consumer retains the original packing, arithmetic and loop order.
    class TileExchange
    {
    private:
        uint32_t m_Width = 0;
        std::string m_Size;
        std::string m_Element[2];
        std::string m_Counter;
        std::string m_Local[2];
        std::string m_Array[2];
        std::string m_Prefix;
        std::string m_Advance;
        std::string m_Helpers;
        bool m_Unsigned = false;
        bool m_Strips = false;
        bool m_Leader = false;
        bool m_Reversed = false;
        bool m_Four = false;

        static std::string NameAfter(
            std::string const& Text,
            std::string const& Marker)
        {
            auto Start = Text.find(Marker);
            if (Start == std::string::npos)
            {
                return {};
            }
            Start += Marker.size();
            auto End = Text.find_first_of(" ;)\n", Start);
            auto Name = Text.substr(Start, End - Start);
            return Identifier(Name) ? Name : "";
        }

        static bool Take(std::string& Text, std::string const& Prefix)
        {
            if (Text.compare(0, Prefix.size(), Prefix))
            {
                return false;
            }
            Text.erase(0, Prefix.size());
            return true;
        }

        // Consume a complete Cross block, not just the first nested arm.
        static bool Extract(
            std::string& Text,
            std::string const& Header,
            std::string& Block)
        {
            auto End = Close(Text, Header.size() - 1);
            if (Text.compare(0, Header.size(), Header) ||
                End == std::string::npos)
            {
                return false;
            }
            Block = Text.substr(Header.size(), End - Header.size());
            Text.erase(0, End + 1);
            return true;
        }

        // Cross may put a uniform bound load inside a for(;;) with an
        // explicit continue and break. Match all three loads (full tiles,
        // tail guard and tail count) before restoring the counted loop.
        bool NormalizeLoop(std::string const& Head, std::string& Body)
        {
            std::string Loop = "\n    for (;;)\n    {";
            auto Begin = Body.find(Loop);
            if (Begin == std::string::npos)
            {
                return true;
            }
            std::string Tail = Body.substr(Begin);
            std::string Text;
            if (!Extract(Tail, Loop, Text))
            {
                return false;
            }
            auto Full = NameAfter(Text, "\n            ");
            auto Bound = NameAfter(Text, " = ");
            auto K = NameAfter(Text, "if ((");
            auto Last = std::to_string(this->m_Width - 1);
            auto Test = "(" + K + " + " + Last + ") < ";
            auto Step = K + " += " + this->m_Size;
            std::string Block;
            if (Full.empty() || K.empty() || Bound.empty() ||
                (Head.find("static const int " + Bound + " = ") ==
                    std::string::npos && Head.find("int " + Bound +
                    " : packoffset(") == std::string::npos) ||
                Body.find(" " + Bound + " = ") != std::string::npos ||
                !Extract(Text, "\n        {\n            " + Full + " = " +
                    Bound + ";\n        }\n        if (" + Test + Full +
                    ")\n        {", Block) ||
                Text != "\n        else\n        {\n            break;"
                    "\n        }\n    ")
            {
                return false;
            }
            auto End = "\n            " + Step +
                ";\n            continue;\n        ";
            if (Block.size() < End.size() ||
                Block.compare(Block.size() - End.size(), End.size(), End))
            {
                return false;
            }
            Block.resize(Block.size() - End.size());
            ReplaceAccess(Block, "\n    ", "\n");
            auto Guard = NameAfter(Tail, "\n    int ");
            auto Count = NameAfter(Tail, "\n        int ");
            if (Guard.empty() || Count.empty() || !Take(Tail,
                "\n    int " + Guard + " = 0;\n    {\n        " + Guard +
                " = " + Bound + ";\n    }\n    if (" + K + " < " + Guard +
                ")\n    {\n        int " + Count + " = 0;\n        {" +
                "\n            " + Count + " = " + Bound + ";\n        }"))
            {
                return false;
            }
            auto Remain = NameAfter(Tail, "\n        int ");
            if (Remain.empty() || !Take(Tail, "\n        int " + Remain +
                " = " + Count + " - " + K + ";") ||
                FindName(Block, Full) != std::string::npos ||
                FindName(Tail, Guard) != std::string::npos ||
                FindName(Tail, Count) != std::string::npos ||
                FindName(Tail, Full) != std::string::npos)
            {
                return false;
            }
            Body.resize(Begin);
            Body += "\n    for (; " + Test + Bound + "; " + Step + ")\n    {" +
                Block + "\n    }\n    if (" + K + " < " + Bound +
                ")\n    {\n        int " + Remain + " = " + Bound + " - " + K +
                ";" + Tail;
            return true;
        }

        // Only accept a terminal publication or complete if/else tree. Folded
        // specialization arms can also be unconditional braced statements.
        static bool Publication(
            std::string const& Block,
            std::string const& Store,
            uint32_t Depth = 0)
        {
            auto Write = Block.find(Store);
            if (Depth > 32 || Write == std::string::npos)
            {
                return false;
            }
            size_t Start = 0;
            while (Start < Write)
            {
                auto Open = Block.find('{', Start);
                if (Open > Write)
                {
                    break;
                }
                auto End = Close(Block, Open);
                if (End == std::string::npos)
                {
                    return false;
                }
                if (End < Write)
                {
                    Start = End + 1;
                    continue;
                }
                if (!Publication(Block.substr(Open + 1, End - Open - 1),
                    Store, Depth + 1))
                {
                    return false;
                }
                auto Next = Block.find_first_not_of(" \n", End + 1);
                if (Next == std::string::npos)
                {
                    // A bare block is unconditional, unlike an if with no else.
                    auto Previous = Open ?
                        Block.find_last_not_of(" \n", Open - 1) :
                        std::string::npos;
                    return Previous == std::string::npos ||
                        Block[Previous] == ';' || Block[Previous] == '}';
                }
                if (Block.compare(Next, 5, "else\n"))
                {
                    return false;
                }
                Open = Block.find_first_not_of(" \n", Next + 5);
                End = Close(Block, Open);
                return End != std::string::npos &&
                    Block.find_first_not_of(" \n", End + 1) == std::string::npos &&
                    Publication(Block.substr(Open + 1, End - Open - 1),
                        Store, Depth + 1);
            }
            return Block.find(';', Write) == Block.find_last_not_of(" \n");
        }

        // A reader can advance integer input cursors by a constant or by a
        // uniform specialization/push value. Derive the same cumulative delta
        // from the block counter, not from the consuming lane's coordinates.
        bool Advances(std::string Text)
        {
            std::string Line = "\n        ";
            while (!Text.empty())
            {
                std::string Factor;
                if (!Text.compare(0, Line.size() + 1, Line + "{"))
                {
                    std::string Load;
                    if (!Extract(Text, Line + "{", Load))
                    {
                        return false;
                    }
                    Factor = NameAfter(Load, Line + "    ");
                    auto Value = NameAfter(Load, " = ");
                    auto Assign = Line + "    " + Factor + " = " + Value + ";";
                    if (Factor.empty() || Value.empty() ||
                        Load != Assign + Line || this->m_Prefix.find(
                            "int " + Factor + " = 0;") == std::string::npos ||
                        this->m_Prefix.find(" " + Value + " = ") !=
                            std::string::npos)
                    {
                        return false;
                    }
                    this->m_Advance += Assign;
                }
                auto Name = NameAfter(Text, Line);
                auto Update = Line + Name + " += ";
                if (Name.empty() || !Take(Text, Update) || this->m_Prefix.find(
                    "int " + Name + " = ") == std::string::npos)
                {
                    return false;
                }
                auto Stride = this->m_Size;
                if (!Factor.empty())
                {
                    Stride = "(" + Stride + " * " + Factor + ")";
                    if (!Text.compare(0, 2, "(("))
                    {
                        Stride = "(" + Stride + " * 4)";
                    }
                }
                else if ((this->m_Strips && !this->m_Leader) ||
                    this->m_Reversed)
                {
                    Stride = std::to_string(this->m_Width * 4);
                }
                if (!Take(Text, Stride + ";"))
                {
                    return false;
                }
                this->m_Advance += Update + "int(uint(" + this->m_Counter +
                    ") / " + this->m_Size + "u * uint(" + Stride + "));";
            }
            return true;
        }

        // Square tiles either have one assignment per lane, a whole branch
        // tree choosing one value, or consecutive fixed component stores.
        static bool TakePublication(
            std::string& Text,
            std::string const& Store,
            std::string& Code)
        {
            auto Write = Text.find(Store);
            if (Write == std::string::npos)
            {
                return false;
            }
            uint32_t Depth = 0;
            for (size_t N = 0; N < Text.size(); ++N)
            {
                if (Text[N] == '{')
                {
                    ++Depth;
                }
                else if (Text[N] == '}')
                {
                    if (!Depth)
                    {
                        return false;
                    }
                    --Depth;
                }
                if (N < Write || Depth || (Text[N] != ';' && Text[N] != '}'))
                {
                    continue;
                }
                auto Next = Text.find_first_not_of(" \n", N + 1);
                if (Next != std::string::npos &&
                    !Text.compare(Next, 5, "else\n"))
                {
                    continue;
                }
                Code = Text.substr(0, N + 1);
                Text.erase(0, N + 1);
                return Publication(Code, Store);
            }
            return false;
        }

        // A strip can be published under either arm of an input-layout
        // branch. Preserve the branch and substitute the requested index
        // inside each complete loop. Each arm must publish exactly once.
        static bool StripLoop(
            std::string& Text,
            std::string const& Base,
            std::string const& Lane,
            std::string const& Limit,
            std::string const& Indent)
        {
            auto Loop = Indent + "for (int ";
            auto Start = Text.find(Loop);
            auto Step = NameAfter(Text, Loop);
            auto Temps = Text.substr(0, Start);
            if (Start == std::string::npos || Step.empty() ||
                Temps.find_first_of("{}(") != std::string::npos)
            {
                return false;
            }
            Text.erase(0, Start);
            std::string Body;
            auto Store = Lane.empty() ? "] = " : "][" + Lane + "] = ";
            if (!Extract(Text, Loop + Step + " = 0; " + Step + " < " +
                Limit + "; " + Step + "++)" + Indent + "{", Body) ||
                Text.find_first_not_of(" \n") != std::string::npos ||
                !ReplaceAccess(Body, Base + Step + Store,
                    Base + "YukariIndex" + Store))
            {
                return false;
            }
            Text = Temps + Indent + "const int " + Step +
                " = YukariIndex;" + Body;
            return true;
        }

        static bool StripPublication(
            std::string& Text,
            std::string const& Base,
            std::string const& Lane,
            std::string const& Limit)
        {
            std::string Line = "\n            ";
            auto Branch = Text.find(Line + "if (");
            if (Branch == std::string::npos ||
                Text.find("for (") < Branch)
            {
                return StripLoop(Text, Base, Lane, Limit, Line);
            }
            auto End = Text.find(")" + Line + "{", Branch);
            if (End == std::string::npos || Text.find("YukariShared") < End)
            {
                return false;
            }
            auto Header = Text.substr(0, End + Line.size() + 2);
            auto Else = Line + "else" + Line + "{";
            std::string First;
            std::string Second;
            if (!Extract(Text, Header, First) || !Extract(Text, Else, Second) ||
                Text.find_first_not_of(" \n") != std::string::npos ||
                !StripLoop(First, Base, Lane, Limit, Line + "    ") ||
                !StripLoop(Second, Base, Lane, Limit, Line + "    "))
            {
                return false;
            }
            Text = Header + First + "}" + Else + Second + "}";
            return true;
        }

        bool Producer(
            std::string& Producers,
            std::string& Reader,
            std::string& Values,
            uint32_t N,
            std::string const& Index,
            std::string const& Limit,
            bool Full)
        {
            bool Leader = this->m_Leader && N == 1;
            bool Strip = this->m_Strips && !Leader;
            auto Axis = this->m_Strips || this->m_Reversed ? 1 - N : N;
            auto const& Lane = this->m_Local[Axis];
            auto const& Row = this->m_Local[1 - Axis];
            auto Base = this->m_Array[N] + "[" + Row + "][";
            auto Bound = Strip ? "4" : this->m_Unsigned ?
                "uint(" + Limit + ")" : Limit;
            bool Guarded = this->m_Strips || !Full ||
                this->m_Element[N] == "int4";
            std::string Branch;
            auto Test = Leader ? " == 0" : " < " + Bound;
            if (Guarded && !Extract(Producers, "\n        if (" + Lane +
                Test + ")\n        {", Branch))
            {
                return false;
            }
            auto& Text = Guarded ? Branch : Producers;
            if (this->m_Strips)
            {
                if (!StripPublication(Text, Base, Leader ? "" : Lane, Limit))
                {
                    return false;
                }
                Base += Leader ? "YukariIndex" : "YukariIndex][";
            }
            uint32_t Components = !Strip && this->m_Four && !N ? 4u : 1u;
            for (uint32_t C = 0; C < Components; ++C)
            {
                auto Suffix = Components == 1 ? "" :
                    "[" + std::to_string(C) + "]";
                auto Store = Base + (Leader ? "" : Lane) + "]" + Suffix + " = ";
                std::string Code;
                if (!TakePublication(Text, Store, Code) ||
                    !ReplaceAccess(Code, Store, "return ") ||
                    Code.find("YukariShared") != std::string::npos ||
                    Code.find("gl_") != std::string::npos ||
                    Code.find(" += ") != std::string::npos ||
                    Code.find("for (") != std::string::npos ||
                    Code.find("while (") != std::string::npos)
                {
                    return false;
                }
                auto Function = "YukariTileRead" + std::to_string(N) +
                    (Full ? "Full" : "Last") + std::to_string(C);
                auto const& Type = this->m_Element[N];
                this->m_Helpers += Type + " " + Function +
                    "(uint3 YukariGlobal, uint3 YukariLocal, const int " +
                    this->m_Counter + ", const int YukariIndex)\n{" +
                    this->m_Prefix + this->m_Advance + Code + "\n}\n\n";
                bool Words = Type == "int";
                for (uint32_t I = 0; I < (Strip || Words ? 4u : 1u); ++I)
                {
                    auto Part = std::to_string(I);
                    auto At = Words ? Index + " + " + Part : Index;
                    auto Access = this->m_Array[N] + "[" + Row + "][" +
                        At + "]" + Suffix + (Strip ? "[" + Part + "]" : "");
                    auto Value = Function + "Value" + Part;
                    if (!ReplaceAccess(Reader, Access, Value))
                    {
                        return false;
                    }
                    std::string Id = Leader ? "0" : Strip ? Part : At;
                    auto Local = Axis ? "uint3(" + Row + ", " + Id + ", 0)" :
                        "uint3(" + Id + ", " + Row + ", 0)";
                    Values += "\n            const " + Type + " " +
                        Value + " = " + Function + "(gl_GlobalInvocationID - "
                        "gl_LocalInvocationID + " + Local + ", " + Local +
                        ", " + this->m_Counter + ", " + Index + ");";
                }
            }
            return !Guarded || Text.find_first_not_of(" \n") ==
                std::string::npos;
        }

        // Only straight-line, local declarations and accumulator additions
        // may consume a tile. No accumulator is a producer live-in, including
        // through a component alias. Reject other loop-carried state.
        static bool IndependentConsumer(
            std::string const& Body,
            std::string const& Producers,
            std::string const& Locals)
        {
            std::string Previous;
            for (size_t Start = 0;;)
            {
                // Bare scopes contain e.g. a local matrix transpose.
                Start = Body.find_first_not_of(" \n{}", Start);
                if (Start == std::string::npos)
                {
                    return true;
                }
                auto End = Body.find_first_of(";{}", Start);
                if (End == std::string::npos || Body[End] != ';')
                {
                    return false;
                }
                auto Line = Body.substr(Start, End - Start);
                auto Add = Line.find(" += ");
                if (Add != std::string::npos)
                {
                    auto Name = Line.substr(0, Line.find_first_of(" ."));
                    if (!Identifier(Name) || FindName(Producers, Name) !=
                        std::string::npos)
                    {
                        return false;
                    }
                }
                else if (Line.find(" = ") == std::string::npos)
                {
                    return false;
                }
                else if (Line.compare(0, 6, "float ") &&
                    Line.compare(0, 7, "float4 ") &&
                    Line.compare(0, 9, "float4x4 ") &&
                    Line.compare(0, 4, "int ") && Line.compare(0, 5, "int4 ") &&
                    Line.compare(0, 6, "uint2 "))
                {
                    auto Equal = Line.find(" = ");
                    auto Name = Line.substr(0, Equal);
                    auto Value = Line.substr(Equal + 3);
                    auto Sum = "int4 " + Value + " = " + Name + " + int4(";
                    if (!Identifier(Name) || FindName(Producers, Name) !=
                        std::string::npos ||
                        (Locals.find("float4 " + Name + " = 0.0f.xxxx;") ==
                            std::string::npos && (!Identifier(Value) ||
                            Previous.compare(0, Sum.size(), Sum))))
                    {
                        return false;
                    }
                }
                Previous = std::move(Line);
                Start = End + 1;
            }
        }

        bool Forward(std::string& Block, std::string const& Remainder)
        {
            bool Full = Remainder.empty();
            std::string Sync = "\n        GroupMemoryBarrierWithGroupSync();";
            auto Barrier = Block.find(Sync);
            if (Barrier == std::string::npos || WritesOutput(Block) ||
                Block.find("return") != std::string::npos ||
                Block.find("break;") != std::string::npos ||
                Block.find("continue;") != std::string::npos)
            {
                return false;
            }
            auto Producers = Block.substr(0, Barrier);
            auto Reader = Block.substr(Barrier + Sync.size());
            std::string Begin = "\n        for (int ";
            std::string Locals;
            while (!Reader.compare(0, 16, "\n        float4 "))
            {
                auto Name = NameAfter(Reader, "float4 ");
                auto Init = "\n        float4 " + Name + " = 0.0f.xxxx;";
                if (Name.empty() || !Take(Reader, Init))
                {
                    return false;
                }
                Locals += Init;
            }
            auto Index = NameAfter(Reader, Begin);
            auto Limit = Full ? this->m_Size : Remainder;
            bool Words = this->m_Element[0] == "int";
            if (Words)
            {
                Limit = std::to_string(this->m_Width / 4);
            }
            auto Header = Begin + Index + " = 0; " + Index + " < " +
                Limit + "; " + Index + "++)\n        {";
            auto Last = Close(Reader, Header.size() - 1);
            auto End = Full ? Sync + "\n    " : "\n    ";
            if (Index.empty() || Reader.compare(0, Header.size(), Header) ||
                Last == std::string::npos || Reader.size() < Last + 1 +
                    End.size() || Reader.compare(Reader.size() - End.size(),
                        End.size(), End))
            {
                return false;
            }
            Reader.resize(Reader.size() - End.size());
            auto Advances = Reader.substr(Last + 1);
            if ((!Full && !Advances.empty()) || !this->Advances(Advances) ||
                !IndependentConsumer(Reader.substr(Header.size(),
                    Last - Header.size()), Producers, this->m_Prefix + Locals))
            {
                return false;
            }
            Reader.resize(Last + 1);
            if (Words)
            {
                std::string Decl = "\n            int ";
                auto Base = NameAfter(Reader, Decl);
                Decl += Base + " = " + Index + " * 4;";
                if (Base.empty() || Reader.compare(Header.size(),
                    Decl.size(), Decl))
                {
                    return false;
                }
                Header += Decl;
                Index = Base;
            }
            std::string Values;
            for (uint32_t N = 0; N != 2; ++N)
            {
                if (!this->Producer(Producers, Reader, Values, N, Index,
                    Limit, Full))
                {
                    return false;
                }
            }
            if (!Producers.empty() || Reader.find("YukariShared") !=
                std::string::npos)
            {
                return false;
            }
            Reader.insert(Header.size(), Values);
            if (Full)
            {
                Reader.insert(9, "[loop] ");
            }
            Block = Locals + Reader + Advances + "\n    ";
            return true;
        }

    public:
        bool Lower(std::string& Source, VkPipeline_T const& Pipeline)
        {
            if (!Pipeline.GlobalId || !Pipeline.LocalId || Pipeline.LocalIndex ||
                Pipeline.LocalSizeZ != 1 || Pipeline.LocalSizeX < 4 ||
                Pipeline.LocalSizeX != Pipeline.LocalSizeY ||
                Source.find("groupshared ") == std::string::npos)
            {
                return false;
            }
            std::string Entry = "void comp_main()\n{";
            auto Main = Source.find(Entry);
            if (Main == std::string::npos)
            {
                return false;
            }
            auto Head = Source.substr(0, Main);
            auto Body = Source.substr(Main + Entry.size());
            auto First = NameAfter(Head, "groupshared ");
            bool Words = First == "int";
            bool Packed = First == "int4";
            bool Pair = First == "int2";
            auto Side = std::to_string(Pipeline.LocalSizeX);
            bool Short = Packed && Head.find("groupshared int4 YukariShared0[" +
                Side + "][3];") != std::string::npos;
            this->m_Reversed = Packed && !Short;
            if (WritesOutput(Head) || (Words && Pipeline.LocalSizeX % 4) ||
                (!Packed && !Pair && !Words && First != "float4" &&
                    First != "float" && First != "uint2"))
            {
                return false;
            }
            this->m_Width = Short || Pair ? 2u : Pipeline.LocalSizeX;
            this->m_Size = std::to_string(this->m_Width);
            this->m_Unsigned = Body.find(" = gl_LocalInvocationID.x;") !=
                std::string::npos;
            for (uint32_t N = 0; N != 2; ++N)
            {
                auto Array = "YukariShared" + std::to_string(N);
                this->m_Array[N] = Array;
                auto Axis = std::string("gl_LocalInvocationID.") +
                    (N ? "y" : "x");
                auto Init = this->m_Unsigned ? " = " + Axis + ";" :
                    " = int(" + Axis + ");";
                auto End = Body.find(Init);
                std::string Type = this->m_Unsigned ? "\n    uint " : "\n    int ";
                auto Start = Body.rfind(Type, End);
                if (End == std::string::npos || Start == std::string::npos)
                {
                    return false;
                }
                auto Name = Start + Type.size();
                this->m_Local[N] = Body.substr(Name, End - Name);
                Body.insert(Start + 5, "const ");
                auto& Element = this->m_Element[N];
                Element = NameAfter(Head, "groupshared ");
                if (Element != First && (First != "float" ||
                    (Element != "float4" && Element != "uint2")))
                {
                    return false;
                }
                auto Decl = "groupshared " + Element + " " + Array +
                    "[" + Side + "][";
                auto Padded = std::to_string(Short ?
                    3u : Pipeline.LocalSizeX + 1);
                bool Four = ReplaceAccess(Head, Decl + this->m_Size +
                    "][4];", "") == 1;
                if (!Identifier(this->m_Local[N]) || (Pair && !Four) ||
                    ((Words || Packed) && Four) ||
                    (!Four && !ReplaceAccess(Head, Decl + Padded + "];", "") &&
                        (Short || !ReplaceAccess(Head, Decl + Side + "];", ""))))
                {
                    return false;
                }
                if (!N)
                {
                    this->m_Four = Four;
                }
                else if (Four)
                {
                    if (!this->m_Four)
                    {
                        return false;
                    }
                    this->m_Strips = true;
                }
            }
            // Four producers for the first strip can be paired with one
            // X=0 producer for a complete, unstriped second row.
            if (this->m_Four && !this->m_Strips && Body.find(
                "\n        if (" + this->m_Local[0] + " == 0)\n        {") !=
                std::string::npos)
            {
                this->m_Strips = true;
                this->m_Leader = true;
            }
            if ((First == "float" && !this->m_Leader) ||
                !this->NormalizeLoop(Head, Body))
            {
                return false;
            }
            bool Counted = Short || Words;
            std::string Loop = Counted ? "\n    for (int " : "\n    for (; (";
            auto& K = this->m_Counter;
            K = NameAfter(Body, Loop);
            Loop += Counted ? K + " = 0; " + K + " < " :
                K + " + " + std::to_string(this->m_Width - 1) + ") < ";
            auto Limit = NameAfter(Body, Loop);
            Loop += Limit + "; " + K + " += " + this->m_Size + ")\n    {";
            auto Begin = Body.find(Loop);
            auto Last = Close(Body, Begin + Loop.size() - 1);
            if (K.empty() || Limit.empty() || Begin == std::string::npos ||
                Last == std::string::npos)
            {
                return false;
            }
            auto Before = Body.substr(0, Begin);
            auto& Prefix = this->m_Prefix;
            Prefix = Before;
            if (Counted)
            {
                auto Z = Prefix.find(" = int(gl_GlobalInvocationID.z);");
                auto Decl = Prefix.rfind("\n    int ", Z);
                if (Z != std::string::npos && Decl < Z)
                {
                    auto Name = Prefix.substr(Decl + 9, Z - Decl - 9);
                    // Local Z is one, so this exit is uniform for the tile.
                    ReplaceAccess(Prefix, "\n    if (" + Name +
                        " >= 1)\n    {\n        return;\n    }", "");
                }
            }
            else if (ReplaceAccess(Prefix, "\n    int " + K + " = 0;", "") != 1)
            {
                return false;
            }
            ReplaceAccess(Prefix, "gl_GlobalInvocationID", "YukariGlobal");
            ReplaceAccess(Prefix, "gl_LocalInvocationID", "YukariLocal");
            if (WritesOutput(Prefix) ||
                Prefix.find("return") != std::string::npos ||
                Prefix.find("gl_") != std::string::npos ||
                Prefix.find("for (") != std::string::npos)
            {
                return false;
            }
            auto Full = Body.substr(Begin + Loop.size(),
                Last - Begin - Loop.size());
            auto Tail = Body.substr(Last + 1);
            if (!this->Forward(Full, {}))
            {
                return false;
            }
            if (!Counted)
            {
                std::string Guard = "\n    if (" + K + " < " + Limit +
                    ")\n    {\n        int ";
                auto Remain = NameAfter(Tail, Guard);
                Guard += Remain + " = " + Limit + " - " + K + ";";
                auto End = Close(Tail, Tail.find('{'));
                if (Remain.empty() || Tail.compare(0, Guard.size(), Guard) ||
                    End == std::string::npos)
                {
                    return false;
                }
                auto Partial = Tail.substr(Guard.size(), End - Guard.size());
                if (!this->Forward(Partial, Remain))
                {
                    return false;
                }
                Tail = Guard + Partial + Tail.substr(End);
            }
            auto Result = Head + this->m_Helpers + Entry + Before + Loop +
                Full + "}" + Tail;
            if (Result.find("YukariShared") != std::string::npos ||
                Result.find("Barrier") != std::string::npos ||
                Result.find("groupshared") != std::string::npos)
            {
                return false;
            }
            Source = std::move(Result);
            Trace("SM4 tiled workgroup exchange side=%u strip=%u",
                Pipeline.LocalSizeX, this->m_Strips ? 1u : 0u);
            return true;
        }
    };
}
