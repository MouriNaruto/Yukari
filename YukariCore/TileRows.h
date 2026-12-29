/*
 * PROJECT:    Yukari
 * FILE:       TileRows.h
 * PURPOSE:    Distribute staged rows across independent output lanes
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "OrderedGroups.h"
#include <charconv>

namespace Yukari::GroupPhases
{
    // Invert a row publication: a lane owns one or more consecutive
    // segments, each a pair of float2 stores. Recompute just the requested
    // pair from immutable inputs, in the producer's coordinates. The
    // consumer then has its own invocation and its own output window.
    class TileRows
    {
    private:
        uint32_t m_Lanes = 0;
        uint32_t m_Segments = 0;
        std::string m_Lane;
        std::string m_Segment;
        std::string m_Step;
        std::string m_Prefix;
        std::string m_Helpers;

        static std::string Name(
            std::string const& Text,
            std::string const& Before)
        {
            auto At = Text.find(Before);
            if (At == std::string::npos)
            {
                return {};
            }
            At += Before.size();
            auto End = Text.find_first_of(" ;)", At);
            auto Value = Text.substr(At, End - At);
            return Identifier(Value) ? Value : "";
        }

        static uint32_t Number(
            std::string const& Text,
            std::string const& Before)
        {
            auto At = Text.find(Before);
            if (At == std::string::npos)
            {
                return 0;
            }
            uint32_t Value = 0;
            auto End = Text.data() + Text.size();
            auto Parsed = std::from_chars(
                Text.data() + At + Before.size(),
                End,
                Value);
            return Parsed.ec == std::errc() ? Value : 0;
        }

        static bool Loop(
            std::string& Text,
            std::string& Index,
            uint32_t& Count)
        {
            auto Start = Text.find("for (uint ");
            Index = Name(Text, "for (uint ");
            auto Header = "for (uint " + Index + " = 0u; " + Index + " < ";
            Count = Number(Text, Header);
            Header += std::to_string(Count) + "u; " + Index + "++)\n";
            auto Open = Text.find('{');
            auto End = Close(Text, Open);
            auto First = Text.find_first_not_of(" \n");
            if (!Count ||
                Index.empty() ||
                Start >= Open ||
                (First != Start && Text.substr(First, Start - First) !=
                    (Count == 1 ? "[unroll] " : "[loop] ")) ||
                End == std::string::npos ||
                Text.compare(Start, Header.size(), Header) ||
                Text.find_first_not_of(" ", Start + Header.size()) != Open ||
                Text.find_first_not_of(" \n", End + 1) != std::string::npos)
            {
                return false;
            }
            Text = Text.substr(Open + 1, End - Open - 1);
            return true;
        }

        // No producer may update loop-carried state. Conversely a reader
        // may accumulate only into a private scalar not used by a producer.
        bool Local(
            std::string const& Text,
            std::string const* Producers = nullptr) const
        {
            if (Text.find("++") != std::string::npos ||
                Text.find("--") != std::string::npos)
            {
                return false;
            }
            for (auto At = Text.find_first_not_of(" \n{}");
                At != std::string::npos;)
            {
                auto End = Text.find('\n', At);
                auto Line = Text.substr(At, End - At);
                auto Id = Line.substr(0, Line.find(' '));
                bool Declaration = Id == "uint" || Id == "float" ||
                    Id == "float4";
                bool Selection = !Producers && (Id == "if" || Id == "else");
                bool Store = !Producers && (Id == "YukariPair.xy" ||
                    Id == "YukariPair.zw");
                if (!Declaration && !Selection && !Store)
                {
                    auto Update = Id + (Producers ? " += " : " *= ");
                    if (!Identifier(Id) ||
                        Line.compare(0, Update.size(), Update))
                    {
                        return false;
                    }
                    if (Producers)
                    {
                        auto Decl = "\n    float " + Id + " = ";
                        if (FindName(*Producers, Id) != std::string::npos ||
                            this->m_Prefix.find(Decl) == std::string::npos)
                        {
                            return false;
                        }
                    }
                    else if (Text.find("float4 " + Id + " = ") >= At)
                    {
                        return false;
                    }
                }
                if (End == std::string::npos)
                {
                    break;
                }
                At = Text.find_first_not_of(" \n{}", End + 1);
            }
            return true;
        }

        static std::string Divisor(uint32_t Count)
        {
            auto Value = std::to_string(Count) + "u";
            return "((" + Value + " == 0u) ? 1u : " + Value + ")";
        }

        bool Fixed(
            std::string const& Id,
            std::string const& Value) const
        {
            auto const& Text = this->m_Prefix;
            auto Decl = "\n    uint " + Id + " = " + Value + ";";
            if (!Identifier(Id) || Text.find(Decl) == std::string::npos)
            {
                return false;
            }
            for (size_t At = 0; At < Text.size();)
            {
                auto Start = Text.find_first_not_of(" \n", At);
                if (Start == std::string::npos)
                {
                    break;
                }
                if (!Text.compare(Start, Id.size(), Id) &&
                    Text[Start + Id.size()] == ' ')
                {
                    return false;
                }
                auto End = Text.find('\n', Start);
                if (End == std::string::npos)
                {
                    break;
                }
                At = End + 1;
            }
            return true;
        }

        bool Reads(
            std::string& Reader,
            std::string const& Array,
            std::string const& Function,
            uint32_t Stride,
            uint32_t Rows) const
        {
            auto Start = "float4(" + Array + "[((";
            auto Suffix = ") * " + std::to_string(Stride) + "u) + (" +
                this->m_Segment + " * 2u)";
            bool Found = false;
            for (auto At = Reader.find(Start); At != std::string::npos;
                At = Reader.find(Start, At))
            {
                auto First = At + Start.size();
                auto Stop = Reader.find(" + ", First);
                if (Stop == std::string::npos)
                {
                    return false;
                }
                auto Axis = Reader.substr(First, Stop - First);
                auto Init = "uint " + Axis + " = " + this->m_Lane;
                auto Width = Number(this->m_Prefix, Init + " / ((");
                bool Quotient = Width != 0;
                if (!Quotient)
                {
                    Width = Number(this->m_Prefix, Init + " % ((");
                }
                if (!Width ||
                    Width > this->m_Lanes ||
                    this->m_Lanes % Width ||
                    !this->Fixed(Axis, this->m_Lane +
                        (Quotient ? " / " : " % ") + Divisor(Width)))
                {
                    return false;
                }
                auto Limit = Quotient ? this->m_Lanes / Width : Width;
                auto Offset = Number(Reader.substr(At), Start + Axis + " + ");
                auto Row = Axis + " + " + std::to_string(Offset) + "u";
                auto Address = "((" + Row + Suffix;
                auto Pair = "float4(" + Array + "[" + Address + "], " +
                    Array + "[(" + Address + ") + 1u])";
                if (Limit > Rows ||
                    Offset > Rows - Limit ||
                    Reader.compare(At, Pair.size(), Pair))
                {
                    return false;
                }
                Reader.replace(At, Pair.size(), Function + "(" + Row + ", " +
                    this->m_Segment + ", " + this->m_Step + ")");
                Found = true;
            }
            return Found;
        }

        // Each complete arm must end with both stores at its own scope.
        // Earlier nested selections may compute the values, not publish.
        static size_t ArmEnd(
            std::string const& Code,
            size_t Open,
            std::string const& Low,
            std::string const& High)
        {
            auto End = Close(Code, Open);
            auto Left = Code.find(Low, Open);
            auto Right = Code.find(High, Open);
            auto Nested = Code.rfind('}', End - 1);
            if (End == std::string::npos ||
                Left >= Right ||
                Right >= End ||
                (Nested != std::string::npos && Nested >= Left) ||
                Code.find('{', Left) < End)
            {
                return std::string::npos;
            }
            return End;
        }

        bool Forward(
            std::string& Head,
            std::string& Reader,
            std::string const& Producer,
            uint32_t Bank)
        {
            auto Array = "YukariShared" + std::to_string(Bank);
            auto Function = "YukariFetch" + std::to_string(Bank);
            auto Code = Producer;
            uint32_t Copies = 1;
            std::string Index;
            if (Bank && !Loop(Code, Index, Copies))
            {
                return false;
            }
            if (this->m_Segments % Copies)
            {
                return false;
            }
            auto Width = this->m_Segments / Copies;
            auto Rows = this->m_Lanes / Width;
            auto Row = Name(Code, Array + "[(");
            auto Segment = Name(Code, "uint ");
            auto Init = "uint " + Segment + " = ";
            auto First = Name(Code, Init);
            auto Value = this->m_Lane + " % " + Divisor(Width);
            auto Size = std::to_string(Copies) + "u";
            if (Bank)
            {
                Value = "(" + Value + ") * " + Size;
            }
            auto Base = "(" + Row + " * ";
            auto Stride = Number(Code, Array + "[" + Base);
            auto Length = Number(Head, "groupshared float2 " + Array + "[");
            auto Decl = "groupshared float2 " + Array + "[" +
                std::to_string(Length) + "];";
            auto Assignment = Init + First + (Bank ? " + " + Index : "") + ";";
            if (!Rows ||
                this->m_Lanes % Width ||
                Stride < 2 * this->m_Segments ||
                Stride > Length / Rows ||
                ReplaceAccess(Head, Decl, "") != 1 ||
                !this->Fixed(Row, this->m_Lane + " / " + Divisor(Width)) ||
                !this->Fixed(First, Value) ||
                Code.find(Assignment) == std::string::npos ||
                !this->Reads(Reader, Array, Function, Stride, Rows))
            {
                return false;
            }
            auto Address = Base + std::to_string(Stride) + "u) + (" +
                Segment + " * 2u)";
            auto Low = Array + "[" + Address + "] = ";
            auto High = Array + "[(" + Address + ") + 1u] = ";
            auto Test = Code.find("if (");
            auto Open = Code.find('{');
            auto End = ArmEnd(Code, Open, Low, High);
            if (Test >= Open ||
                End == std::string::npos ||
                Code.find(Assignment) >= Test)
            {
                return false;
            }
            auto Next = Code.find_first_not_of(" \n", End + 1);
            if (Next == std::string::npos || Code.compare(Next, 5, "else\n"))
            {
                return false;
            }
            Open = Code.find_first_not_of(" \n", Next + 5);
            End = ArmEnd(Code, Open, Low, High);
            if (End == std::string::npos ||
                Code.find_first_not_of(" \n", End + 1) != std::string::npos ||
                ReplaceAccess(Code, Low, "YukariPair.xy = ") != 2 ||
                ReplaceAccess(Code, High, "YukariPair.zw = ") != 2 ||
                !this->Local(Code))
            {
                return false;
            }
            auto Prefix = this->m_Prefix;
            ReplaceAccess(Prefix, "gl_LocalInvocationID.x", "YukariOwner");
            if (Prefix.find("gl_LocalInvocationID") != std::string::npos)
            {
                return false;
            }
            this->m_Helpers += "float4 " + Function + "(uint YukariRow, "
                "uint YukariPart, uint " + this->m_Step + ")\n{\n"
                "    uint YukariOwner = YukariRow * " + std::to_string(Width) +
                "u + YukariPart / " + Size + ";\n    float4 YukariPair;\n";
            if (Bank)
            {
                this->m_Helpers += "    uint " + Index + " = YukariPart % " +
                    Size + ";\n";
            }
            this->m_Helpers += Prefix + Code + "\n    return YukariPair;\n}\n";
            return true;
        }

    public:
        static bool Candidate(
            spirv_cross::CompilerHLSL& Compiler,
            std::vector<uint32_t> const& Words,
            AtomicOrder const& Order)
        {
            if (!Order.Eligible ||
                Order.Required ||
                Order.Private ||
                !Order.Loop ||
                Order.Barriers != 2 ||
                Order.LocalBarriers != Order.Barriers)
            {
                return false;
            }
            uint32_t Rows = 0;
            uint32_t Elements = 0;
            for (size_t I = 5; I < Words.size(); I += Words[I] >> 16)
            {
                auto Code = Words.data() + I;
                auto Op = static_cast<spv::Op>(Code[0] & 0xffff);
                auto Length = Code[0] >> 16;
                if (Op == spv::OpFunctionCall ||
                    Op == spv::OpMemoryBarrier ||
                    Op == spv::OpExtInst ||
                    Op == spv::OpArrayLength ||
                    Op == spv::OpCopyMemory ||
                    Op == spv::OpCopyMemorySized ||
                    Op == spv::OpDecorationGroup ||
                    (Op == spv::OpLoad && Length != 4) ||
                    (Op == spv::OpStore && Length != 3) ||
                    (Op == spv::OpDecorate && Length >= 3 &&
                        Code[2] == spv::DecorationVolatile) ||
                    (Op == spv::OpMemberDecorate && Length >= 4 &&
                        Code[3] == spv::DecorationVolatile))
                {
                    return false;
                }
                if (Op == spv::OpVariable && Length == 4 &&
                    Code[3] == spv::StorageClassWorkgroup)
                {
                    auto const& Type = Compiler.get_type(Code[1]);
                    if (Type.basetype != spirv_cross::SPIRType::Float ||
                        Type.columns != 1 ||
                        Type.vecsize != 2 ||
                        Type.array.size() != 1 ||
                        !Type.array_size_literal[0] ||
                        Type.array[0] > SharedBytes / 8 - Elements)
                    {
                        return false;
                    }
                    Elements += Type.array[0];
                    ++Rows;
                }
            }
            return Rows == 2;
        }

        bool Lower(
            std::string& Source,
            VkPipeline_T const& Pipeline,
            uint32_t Count)
        {
            std::string Main = "void comp_main()\n{";
            auto Start = Source.find(Main);
            auto End = Source.find("\n}\n", Start);
            if (End == std::string::npos ||
                Pipeline.LocalSizeY != 1 ||
                Pipeline.LocalSizeZ != 1 ||
                !Pipeline.LocalId ||
                Pipeline.LocalIndex ||
                Pipeline.GlobalId ||
                MultipleWriters(Source, Count) ||
                Source.find("YukariFetch") != std::string::npos ||
                Source.find("YukariPair") != std::string::npos ||
                Source.find("YukariOwner") != std::string::npos ||
                Source.find("YukariPart") != std::string::npos ||
                Source.find("YukariRow") != std::string::npos ||
                Source.find("YukariStep") != std::string::npos ||
                Source.find(".Interlocked") != std::string::npos)
            {
                return false;
            }
            for (uint32_t I = 0; I < Count; ++I)
            {
                auto View = "YukariBinding" + std::to_string(I);
                if (Source.find(View + ".Store") != std::string::npos &&
                    Source.find(View + ".Load") != std::string::npos)
                {
                    return false;
                }
            }
            auto Head = Source.substr(0, Start);
            auto Begin = Start + Main.size();
            auto Body = Source.substr(Begin, End - Begin);
            std::vector<std::string> Parts;
            auto Outer = UniformLoop(Head, Body, 2, Parts);
            if (Outer.empty() ||
                Parts.size() != 4 ||
                Body.find("while (") != std::string::npos ||
                Body.find("YukariGate") != std::string::npos ||
                Parts[3].find(".Store(") == std::string::npos ||
                Parts[3].find("for (") != std::string::npos)
            {
                return false;
            }
            this->m_Lanes = Pipeline.LocalSizeX;
            this->m_Prefix = Parts[0];
            this->m_Step = Name(Outer, "const uint ");
            this->m_Lane = Name(this->m_Prefix, "uint ");
            auto& Producers = Parts[1];
            auto& Reader = Parts[2];
            auto LoopStart = Producers.find("for (uint ");
            auto Split = Producers.rfind('\n', LoopStart);
            if (LoopStart == std::string::npos ||
                Split == std::string::npos ||
                this->m_Step.empty() ||
                !this->Fixed(this->m_Lane, "gl_LocalInvocationID.x") ||
                this->m_Prefix.find("++") != std::string::npos ||
                this->m_Prefix.find("--") != std::string::npos ||
                this->m_Prefix.find(".Store") != std::string::npos ||
                Producers.find(".Store") != std::string::npos ||
                Producers.find("gl_LocalInvocationID") != std::string::npos ||
                !Loop(Reader, this->m_Segment, this->m_Segments) ||
                this->m_Segments > SharedBytes / 16 ||
                !this->Local(Reader, &Producers) ||
                !this->Forward(Head, Reader, Producers.substr(0, Split), 0) ||
                !this->Forward(Head, Reader, Producers.substr(Split), 1))
            {
                return false;
            }
            auto Result = Head + this->m_Helpers + Main + this->m_Prefix +
                Outer + "[loop] for (uint " + this->m_Segment + " = 0u; " +
                this->m_Segment + " < " + std::to_string(this->m_Segments) +
                "u; ++" + this->m_Segment + ")\n{" + Reader + "}\n}\n" +
                Parts[3] + Source.substr(End);
            if (Result.find("YukariShared") != std::string::npos ||
                Result.find("groupshared") != std::string::npos ||
                Result.find("Barrier") != std::string::npos)
            {
                return false;
            }
            Source.swap(Result);
            Trace("Independent tile lanes=%u segments=%u",
                this->m_Lanes,
                this->m_Segments);
            return true;
        }
    };
}
