/*
 * PROJECT:    Yukari
 * FILE:       StorageAccess.h
 * PURPOSE:    Lower storage accesses for shader models 4 and 5
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "ComputeStorage.h"
#include "LiteralStores.h"
#include <algorithm>
#include <cctype>
#include <string_view>

namespace Yukari
{
    inline uint32_t ReplaceAccess(
        std::string& Text,
        std::string const& From,
        std::string const& To)
    {
        uint32_t Count = 0;
        size_t Start = 0;
        while ((Start = Text.find(From, Start)) != std::string::npos)
        {
            Text.replace(Start, From.size(), To);
            Start += To.size();
            ++Count;
        }
        return Count;
    }

    // Match the complete retry loop, including the exact data flow from
    // the first relaxed compare/exchange through the single lane assignment
    // to the second exchange. Do not lower a general atomic operation.
    class LaneUpdate
    {
    private:
        std::string_view m_Text;

        bool Take(std::string_view Token)
        {
            size_t Start = this->m_Text.find_first_not_of(" \r\n\t");
            if (Start == std::string_view::npos ||
                this->m_Text.substr(Start, Token.size()) != Token)
            {
                return false;
            }
            this->m_Text.remove_prefix(Start + Token.size());
            return true;
        }

        std::string Name()
        {
            if (!this->Take(""))
            {
                return {};
            }
            auto Size = this->m_Text.find_first_not_of(
                "_0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ");
            if (!Size || Size == std::string_view::npos)
            {
                return {};
            }
            std::string Result(this->m_Text.substr(0, Size));
            this->m_Text.remove_prefix(Size);
            return Result;
        }

    public:
        bool Lower(
            std::string& Source,
            size_t Exchange,
            VkPipeline_T& Pipeline)
        {
            size_t Begin = Source.rfind("for (;;)", Exchange);
            if (Begin == std::string::npos)
            {
                return false;
            }
            this->m_Text = std::string_view(Source).substr(Begin);
            if (!this->Take("for (;;)") || !this->Take("{"))
            {
                return false;
            }
            bool Half = this->Take("uint ");
            if (!Half && !this->Take("int "))
            {
                return false;
            }
            std::string Call = "YukariOutput.InterlockedCompareExchange(";
            auto Read = this->Name();
            if (Read.empty() ||
                !(this->Take(";") || this->Take(Half ? "= 0u;" : "= 0;")) ||
                !this->Take(Call))
            {
                return false;
            }
            auto Word = this->Name();
            auto Address = Word + " * 4 + 0, ";
            if (Word.empty() || !this->Take("* 4 + 0,") ||
                !this->Take(Half ? "0u, 0u, " : "0, 0, ") ||
                !this->Take(Read + ");"))
            {
                return false;
            }
            auto Old = this->Name();
            if (Old.empty() || !this->Take("= ") ||
                !this->Take(Half ? Read + ";" : "int(" + Read + ");"))
            {
                return false;
            }
            bool SignedPair = !Half && this->Take("int2 ");
            if (!SignedPair && !this->Take(Half ? "float2 " : "int4 "))
            {
                return false;
            }
            uint32_t Lanes = Half || SignedPair ? 2 : 4;
            auto Vector = this->Name();
            auto Unpack = Half ? "spvUnpackHalf2x16(" + Old + ");" :
                SignedPair ? "int2((" + Old + " << 16) >> 16, " + Old +
                    " >> 16);" :
                "int4((" + Old + " << 24) >> 24, (" + Old +
                " << 16) >> 24, (" + Old + " << 8) >> 24, " + Old + " >> 24);";
            // A packed bfloat pair is expanded by inserting zero low
            // mantissa bits. Require the matching round-and-pack below.
            bool BFloat = Half && this->Take("= float2(asfloat(" + Old +
                " << uint(16)), asfloat(" + Old + " & 4294901760u));");
            if (Vector.empty() || (!BFloat && !this->Take("= " + Unpack)) ||
                !this->Take(Vector + "["))
            {
                return false;
            }
            auto Lane = this->Name();
            if (Lane.empty() || !this->Take("] = "))
            {
                return false;
            }
            auto Value = this->Name();
            if (Value.empty() || Value == Old || Value == Read ||
                !this->Take(";"))
            {
                return false;
            }
            auto Next = this->Name();
            auto Pack = Half ? "spvPackHalf2x16(" + Vector + ");" :
                SignedPair ? "int((uint(" + Vector + ".x) & 65535u) | ((uint(" +
                    Vector + ".y) & 65535u) << uint(16)));" :
                "int((((uint(" + Vector + ".x) & 255u) | ((uint(" +
                Vector + ".y) & 255u) << uint(8))) | ((uint(" + Vector +
                ".z) & 255u) << uint(16))) | ((uint(" + Vector +
                ".w) & 255u) << uint(24)));";
            if (BFloat)
            {
                Pack = "((asuint(" + Vector + ".x) + 32768u) >> uint(16)) | "
                    "((asuint(" + Vector + ".y) + 32768u) & 4294901760u);";
            }
            if (Next.empty() || !this->Take("= " + Pack) ||
                !this->Take(Call + Address + Old + ", " + Next + ", "))
            {
                return false;
            }
            auto Result = this->Name();
            auto Compared = Half ? Result : "int(" + Result + ")";
            if (Result.empty() || !this->Take(");") ||
                !this->Take("if (" + Compared + " != " + Old + ")") ||
                !this->Take("{") || !this->Take("continue;") ||
                !this->Take("}") || !this->Take("else") ||
                !this->Take("{") || !this->Take("break;") ||
                !this->Take("}") || !this->Take("}"))
            {
                return false;
            }
            if (Lanes > Pipeline.Lanes)
            {
                Pipeline.Lanes = Lanes;
            }
            auto Bits = Half ? "spvPackHalf2x16(float2(" + Value +
                ", 0.0f)) & 65535u" : "uint(" + Value +
                (SignedPair ? ") & 65535u" : ") & 255u");
            if (BFloat)
            {
                Bits = "(asuint(" + Value + ") + 32768u) >> 16u";
            }
            auto Store = Lanes == 2 ? "YukariHalfLane(" : "YukariLane(";
            Source.replace(Begin, Source.size() - this->m_Text.size() - Begin,
                Store + Word + " * " + std::to_string(Lanes) + "u + " + Lane +
                ", " + Bits + ");");
            return true;
        }
    };

    // Local vector component compound assignments are not addressable in
    // SM4. Expand only plain local names with a side-effect-free index.
    inline void LowerVectorUpdates(std::string& Source)
    {
        size_t Start = 0;
        while ((Start = Source.find("] ", Start)) != std::string::npos)
        {
            if (Source.compare(Start, 5, "] += ") &&
                Source.compare(Start, 5, "] *= ") &&
                Source.compare(Start, 5, "] -= "))
            {
                ++Start;
                continue;
            }
            size_t End = Source.find(';', Start);
            size_t Left = Source.rfind('[', Start);
            size_t Begin = Source.rfind('\n', Left);
            ++Start;
            if (Left == std::string::npos || Begin == std::string::npos ||
                End == std::string::npos)
            {
                continue;
            }
            Begin = Source.find_first_not_of(" \t", Begin + 1);
            auto Name = Source.substr(Begin, Left - Begin);
            auto Index = Source.substr(Left + 1, Start - Left - 2);
            auto Operation = Source.substr(Start, End - Start + 1);
            auto Identifier = [](std::string const& Text)
            {
                return !Text.empty() && Text.find_first_not_of(
                    "_0123456789abcdefghijklmnopqrstuvwxyz"
                    "ABCDEFGHIJKLMNOPQRSTUVWXYZ") == std::string::npos;
            };
            if (!Identifier(Name) || !Identifier(Index))
            {
                continue;
            }
            for (uint32_t Width = 2; Width <= 4; ++Width)
            {
                auto Type = "int" + std::to_string(Width) + " " + Name;
                if (Source.find(Type + " = ") >= Begin &&
                    Source.find(Type + ";") >= Begin)
                {
                    continue;
                }
                std::string Code = "{";
                for (uint32_t N = 0; N < Width; ++N)
                {
                    Code += " if (" + Index + " == " + std::to_string(N) +
                        ") " + Name + "." + "xyzw"[N] + Operation;
                }
                Code += " }";
                Source.replace(Begin, End - Begin + 1, Code);
                Start = Begin + Code.size();
                break;
            }
        }
    }

    // FXC can turn a dynamic vector read into a dot with a one-hot mask.
    // An unselected NaN or infinity then contaminates the selected lane.
    // Recognize Cross's vector constructors and half unpack expressions;
    // select bits without floating-point operations or repeated evaluation.
    inline void LowerVectorReads(std::string& Source)
    {
        bool Used = false;
        constexpr char Select[] = "YukariSelectLane(";
        for (std::string Name : { "spvUnpackHalf2x16(", "float2(",
            "float3(", "float4(" })
        {
            size_t Start = 0;
            while ((Start = Source.find(Name, Start)) != std::string::npos)
            {
                auto Begin = Start;
                Start += Name.size();
                if (Begin && ::strchr("_0123456789abcdefghijklmnopqrstuvwxyz"
                    "ABCDEFGHIJKLMNOPQRSTUVWXYZ", Source[Begin - 1]))
                {
                    continue;
                }
                size_t Index = Start;
                uint32_t Depth = 1;
                while (Depth && Index < Source.size())
                {
                    char C = Source[Index++];
                    if (C == '(')
                    {
                        ++Depth;
                    }
                    if (C == ')')
                    {
                        --Depth;
                    }
                }
                if (Index == Source.size() || Source[Index] != '[')
                {
                    continue;
                }
                auto End = Source.find_first_of("[];", Index + 1);
                if (End == std::string::npos || Source[End] != ']')
                {
                    continue;
                }
                Source[End] = ')';
                Source[Index] = ',';
                Source.insert(Begin, Select);
                Used = true;
                Start += sizeof(Select) - 1;
            }
        }
        if (Used)
        {
            Source.insert(0, R"(
float YukariSelectLane(float2 Value, uint Index)
{
    uint2 Bits = asuint(Value);
    return asfloat(Index == 0u ? Bits.x : Bits.y);
}
float YukariSelectLane(float3 Value, uint Index)
{
    uint3 Bits = asuint(Value);
    return asfloat(Index == 0u ? Bits.x : Index == 1u ? Bits.y : Bits.z);
}
float YukariSelectLane(float4 Value, uint Index)
{
    uint4 Bits = asuint(Value);
    uint2 Pair = Index < 2u ? Bits.xy : Bits.zw;
    return asfloat((Index & 1u) == 0u ? Pair.x : Pair.y);
}
)");
            Trace("SM4 floating vector selection lowered");
        }
    }

    // A vector store followed by scalar lane updates and a vector reload
    // is one sequence of accesses to the same bytes. Evaluate each RHS
    // once before publishing any component, including for a permutation.
    inline bool SplitLiteralVectors(std::string& Body, std::string const& Name)
    {
        std::string Code = Body;
        size_t At = 0;
        uint32_t Index = 0;
        while ((At = Code.find(Name, At)) != std::string::npos)
        {
            auto Begin = At;
            At += Name.size();
            bool Load = !Code.compare(At, 4, "Load");
            if (!Load && Code.compare(At, 5, "Store"))
            {
                return false;
            }
            At += Load ? 4 : 5;
            if (Code[At] == '(')
            {
                continue;
            }
            if (Code[At] < '2' || Code[At] > '4' || Code[At + 1] != '(')
            {
                return false;
            }
            auto Width = static_cast<uint32_t>(Code[At] - '0');
            At += 2;
            auto End = Code.find_first_not_of("0123456789", At);
            if (End <= At || End - At > 9 || Code[End] != (Load ? ')' : ','))
            {
                return false;
            }
            auto Base = ::strtoul(Code.c_str() + At, nullptr, 10);
            auto Type = "uint" + std::to_string(Width);
            auto Value = "YukariSplit" + std::to_string(Index++);
            std::string Expansion;
            if (Load)
            {
                Expansion = Type + "(";
            }
            else
            {
                auto Close = Code.find(';', End);
                if (Close == std::string::npos || Code[Close - 1] != ')')
                {
                    return false;
                }
                Expansion = "{ " + Type + " " + Value + " = " +
                    Code.substr(End + 1, Close - End - 2) + "; ";
                End = Close;
            }
            for (uint32_t I = 0; I < Width; ++I)
            {
                auto Offset = std::to_string(Base + I * 4);
                if (Load)
                {
                    Expansion += (I ? ", " : "") + Name + "Load(" + Offset +
                        ")";
                }
                else
                {
                    Expansion += Name + "Store(" + Offset + ", " + Value +
                        "." + "xyzw"[I] + "); ";
                }
            }
            Expansion += Load ? ")" : "}";
            Code.replace(Begin, End + 1 - Begin, Expansion);
            At = Load ? Begin + Expansion.size() : Begin;
        }
        Body.swap(Code);
        return true;
    }

    // Factor straight-line runs of identical word transforms. Require that
    // the only uses of the binding are consecutive, non-overlapping stores,
    // each reading its own address once. The source snapshot is then valid
    // for every read. A repeated or aliased word still needs forwarding.
    inline bool FoldWordRun(std::string& Body, std::string const& Name)
    {
        auto Start = Body.find(Name);
        auto Store = Name + "Store(";
        if (Start == std::string::npos || Body.compare(Start, Store.size(),
            Store) || Body.find_first_of("{}") < Start ||
            Body.rfind('\n', Start) + 5 != Start)
        {
            return false;
        }
        auto First = Start + Store.size();
        auto Comma = Body.find_first_not_of("0123456789", First);
        if (Comma <= First || Comma - First > 9 || Body[Comma] != ',')
        {
            return false;
        }
        auto Word = Body.substr(First, Comma - First);
        auto Load = Name + "Load(";
        auto Read = Body.find(Name, Comma);
        auto End = Body.find(';', Comma);
        auto Access = Load + Word + ")";
        if (Read >= End || End == std::string::npos ||
            Body.compare(Read, Access.size(), Access) ||
            Body.find(Name, Read + Access.size()) < End ||
            Body.find('\n', Comma) < End)
        {
            return false;
        }
        auto Base = ::strtoul(Word.c_str(), nullptr, 10);
        if (Base % 4 || std::to_string(Base) != Word)
        {
            return false;
        }
        auto Before = Body.substr(Comma, Read - Comma);
        auto After = Body.substr(Read + Access.size() - 1,
            End - Read - Access.size() + 2);
        auto Row = [&](std::string const& Offset)
        {
            return Store + Offset + Before + Load + Offset + After;
        };
        uint32_t Limit = Base + 4;
        while (Limit < MaxStorageBytes && !Body.compare(End + 1, 5, "\n    "))
        {
            auto Line = Row(std::to_string(Limit));
            if (Body.compare(End + 6, Line.size(), Line))
            {
                break;
            }
            End += 5 + Line.size();
            Limit += 4;
        }
        if (Limit == Base + 4 || Body.find(Name, End) != std::string::npos)
        {
            return false;
        }
        Body.replace(Start, End + 1 - Start,
            "[loop] for (uint YukariByteAt = " + Word + "u; YukariByteAt < " +
            std::to_string(Limit) + "u; YukariByteAt += 4u)\n    {\n        " +
            Row("YukariByteAt") + "\n    }");
        Trace("SM4 contiguous word transforms=%u", (Limit - Base) / 4);
        return true;
    }

    // Preserve loop-carried reads of an invocation's own SSBO word. Only
    // promote a dominating store followed by accesses to the same invariant
    // address. A write to any other resource rules out descriptor aliasing
    // assumptions. All other invocations continue to see the snapshot.
    inline bool ForwardLaneWord(std::string& Body, std::string const& Name,
        size_t First, std::string& Stores)
    {
        auto Start = First + Name.size() + 6;
        if (Body.compare(First + Name.size(), 6, "Store(") ||
            Body.find_first_of("{}") < First || Body.find(Name) != First ||
            Body.find("YukariCurrentWord") != std::string::npos ||
            First < 4 || Body.compare(First - 4, 4, "    ") ||
            (First != 4 && Body[First - 5] != '\n'))
        {
            return false;
        }
        auto End = Body.find(',', Start);
        auto Index = Body.substr(Start, End - Start);
        auto Scale = Index.find(" * 4 + 0");
        if (End == std::string::npos || Scale == std::string::npos ||
            Scale + 8 != Index.size())
        {
            return false;
        }
        auto Id = Index.substr(0, Scale);
        if (Id != "gl_GlobalInvocationID.x")
        {
            auto Decl = "uint " + Id + " = gl_GlobalInvocationID.x;";
            auto At = Body.find(Decl);
            if (At >= First || Id.empty() || Id.find_first_not_of(
                "_0123456789abcdefghijklmnopqrstuvwxyz"
                "ABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string::npos)
            {
                return false;
            }
            // Reject reassignment, induction variables and pointer escapes.
            auto Token = [](unsigned char C)
            {
                return C == '_' || ::isalnum(C);
            };
            At += Decl.size();
            while ((At = Body.find(Id, At)) != std::string::npos)
            {
                auto After = At + Id.size();
                if (!Token(Body[At - 1]) && !Token(Body[After]) &&
                    Body.compare(At, Index.size(), Index))
                {
                    // A scalar constructor also consumes a value, never
                    // an inout argument or an assignment destination.
                    auto Cast = Body.find_last_not_of(
                        "abcdefghijklmnopqrstuvwxyz", At - 2);
                    if (Body[At - 1] != '(' || Body[After] != ')' ||
                        Cast == std::string::npos || Token(Body[Cast]))
                    {
                        return false;
                    }
                    auto Type = Body.substr(Cast + 1, At - Cast - 2);
                    if (Type != "float" && Type != "int" && Type != "uint")
                    {
                        return false;
                    }
                }
                At = After;
            }
        }
        auto Write = Name + "Store(" + Index + ", ";
        auto Read = Name + "Load(" + Index + ")";
        auto Copy = Body;
        if (!ReplaceAccess(Copy, Read, "YukariCurrentWord"))
        {
            return false;
        }
        std::string Set = "if (((" + Index + ") >> 2u) < YukariWritable) "
            "{ YukariCurrentWord = ";
        while (true)
        {
            auto At = Copy.find(Write);
            if (At == std::string::npos)
            {
                break;
            }
            auto Stop = Copy.find(';', At);
            if (Stop == std::string::npos || Copy[Stop - 1] != ')')
            {
                return false;
            }
            Copy.replace(Stop - 1, 2, "; }");
            Copy.replace(At, Write.size(), Set);
        }
        if (Copy.find(Name) != std::string::npos ||
            Copy.find(".Store") != std::string::npos)
        {
            return false;
        }
        // A load in the first store's value still observes the input.
        // Initialize at the store, after the index has been declared.
        auto Initial = Body.find(Read, First) < Body.find(';', First) ?
            Read : "0u";
        Copy.insert(First, "uint YukariCurrentWord = " + Initial + ";\n    ");
        Body.swap(Copy);
        Stores += "\n    " + Write + "YukariCurrentWord);";
        Trace("Storage lane word forwarded across control flow");
        return true;
    }

    // Preserve program order for independent invocations which repeatedly
    // update the same literal words. Keep the last value in a lane-private
    // register, not a fresh read of the pre-dispatch snapshot each time.
    inline void ForwardLiteralWords(std::string& Source, uint32_t Count)
    {
        std::string Main = "void comp_main()\n{\n";
        auto Begin = Source.find(Main);
        auto End = Source.find("\n}\n", Begin);
        if (Begin == std::string::npos || End == std::string::npos ||
            Source.find("return", Begin) < End)
        {
            return;
        }
        Begin += Main.size();
        std::string Body = Source.substr(Begin, End - Begin);
        std::string Locals;
        std::string Stores;
        bool Folded = false;
        for (uint32_t N = 0; N < Count; ++N)
        {
            auto Name = "YukariBinding" + std::to_string(N) + ".";
            // A straight-line tail of writes after the last load cannot
            // feed any later read. Keep the original vector stores intact.
            auto FirstWrite = Body.find(Name + "Store");
            auto LastRead = Body.rfind(Name + "Load");
            if (FirstWrite == std::string::npos ||
                LastRead == std::string::npos || Source.find(Name) < Begin ||
                (LastRead < FirstWrite && Body.find('}', FirstWrite) ==
                    std::string::npos) || !SplitLiteralVectors(Body, Name))
            {
                continue;
            }
            if (ForwardLaneWord(Body, Name, FirstWrite, Stores))
            {
                break;
            }
            if (FoldWordRun(Body, Name))
            {
                Folded = true;
                continue;
            }
            size_t At = 0;
            std::vector<std::string> Words;
            while ((At = Body.find(Name, At)) != std::string::npos)
            {
                At += Name.size();
                bool Read = !Body.compare(At, 5, "Load(");
                if (!Read && Body.compare(At, 6, "Store("))
                {
                    break;
                }
                At += Read ? 5 : 6;
                auto Stop = Body.find_first_not_of("0123456789", At);
                if (Stop <= At || Stop - At > 9 ||
                    Body[Stop] != (Read ? ')' : ','))
                {
                    break;
                }
                auto Word = Body.substr(At, Stop - At);
                if (::strtoul(Word.c_str(), nullptr, 10) % 4)
                {
                    break;
                }
                if (Read && std::find(Words.begin(), Words.end(), Word) ==
                    Words.end())
                {
                    Words.push_back(Word);
                }
            }
            if (At != std::string::npos)
            {
                continue;
            }
            for (auto const& Word : Words)
            {
                auto Write = Name + "Store(" + Word + ", ";
                auto Read = Name + "Load(" + Word + ")";
                auto Start = Body.find(Write);
                if (Start == std::string::npos)
                {
                    continue;
                }
                auto Value = "YukariPrivate" + std::to_string(N) + "_" + Word;
                auto Dirty = Value + "Written";
                Locals += "uint " + Value + " = " + Read + ";\nbool " +
                    Dirty + " = false;\n";
                ReplaceAccess(Body, Read, Value);
                while ((Start = Body.find(Write)) != std::string::npos)
                {
                    auto Stop = Body.find(';', Start);
                    if (Stop == std::string::npos || Body[Stop - 1] != ')')
                    {
                        return;
                    }
                    Body.replace(Stop - 1, 2, "; " + Dirty + " = true; }");
                    Body.replace(Start, Write.size(), "{ " + Value + " = ");
                }
                Stores += "\n    if (" + Dirty + ") { " + Write + Value +
                    "); }";
            }
        }
        if (Folded || !Stores.empty())
        {
            Source.replace(Begin, End - Begin, Locals + Body + Stores);
            if (!Stores.empty())
            {
                Trace("SM4 private storage words forwarded");
            }
        }
    }

    // A replay reads the original snapshot, even when this invocation
    // has already stored a texel. Remember a single unconditional write
    // in the entry block. Compare byte addresses at run time and forward
    // the packed words, so a read still performs the format conversion.
    inline void ForwardImageStore(
        std::string& Source,
        std::string const& Name,
        std::string const& Id,
        std::string const& Width)
    {
        std::string Main = "void comp_main()\n{\n";
        auto Begin = Source.find(Main);
        auto Store = Name + ".Store" + Width + "(";
        auto Load = Name + ".Load" + Width + "(";
        auto Start = Source.find(Store);
        if (Begin == std::string::npos || Start == std::string::npos ||
            Start < Begin + Main.size() ||
            Source.rfind('\n', Start) + 5 != Start ||
            Source.find_first_of("{}", Begin + Main.size()) < Start ||
            Source.find(Store, Start + 1) != std::string::npos)
        {
            return;
        }
        auto End = Source.find(';', Start);
        auto Close = Source.find("\n}\n", Start);
        auto Read = Source.find(Load, End);
        if (Close == std::string::npos || Read >= Close ||
            Source.find(Load, Close) != std::string::npos ||
            Source.find(Load) < Begin)
        {
            return;
        }
        auto Address = "YukariStoredAt" + Id;
        auto Value = "YukariStoredValue" + Id;
        auto Set = "YukariRemember" + Id;
        auto Get = "YukariRecall" + Id;
        auto Args = Address + ", " + Value;
        auto Type = "uint" + Width;
        auto Call = Get + "(" + Args + ", ";
        while (Read != std::string::npos)
        {
            Source.replace(Read, Load.size(), Call);
            Read = Source.find(Load, Read + Call.size());
        }
        Source.insert(End + 1, "\n    " + Store + Args + ");");
        Source.replace(Start, Store.size(), "uint " + Address + ";\n    " +
            Type + " " + Value + ";\n    " + Set + "(" + Args + ", ");
        Source.insert(Begin, "void " + Set + "(out uint At, out " + Type +
            " V, uint Offset, " + Type + " Data)\n{\n    At = Offset;\n"
            "    V = Data;\n}\n" + Type + " " + Get + "(uint At, " + Type +
            " V, uint Offset)\n{\n    return At == Offset && At != "
            "0xfffffff0u ? V : " + Load + "Offset);\n}\n");
        Trace("Storage image private texel slot=%s", Id.c_str());
    }

    // Keep scalar and vector 32-bit components in consecutive words;
    // convert normalized components only at the shader access. Both paths
    // participate in the same ordering and forwarding as raw SSBO words.
    inline bool LowerWordImage(std::string& Source, uint32_t Slot,
        uint32_t Index, VkFormat Format, VkImageViewType View,
        bool Independent, bool& Query)
    {
        auto Number = std::to_string(Slot);
        auto Id = std::to_string(Index);
        auto Pixel = "YukariPixel" + Id;
        auto Name = "YukariBinding" + Number;
        auto Binding = " " + Name + " : register(u" + Number + ");";
        auto Words = TexelBytes(Format) / 4;
        bool Packed = Format == VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        bool Binary = Format == VK_FORMAT_R16G16B16A16_SFLOAT;
        bool Snorm = Format == VK_FORMAT_R8G8B8A8_SNORM;
        bool Color = Packed || Binary || Snorm ||
            Format == VK_FORMAT_R8G8B8A8_UNORM;
        bool Float = FloatStorage(Format);
        bool Signed = SignedStorage(Format);
        bool PackedInteger = Format == VK_FORMAT_A2B10G10R10_UINT_PACK32;
        bool Narrow = PackedInteger || Format == VK_FORMAT_R8G8B8A8_UINT ||
            Format == VK_FORMAT_R8G8B8A8_SINT ||
            Format == VK_FORMAT_R16G16B16A16_UINT ||
            Format == VK_FORMAT_R16G16B16A16_SINT;
        std::string Scalar = Float ? "float" : Signed ? "int" : "uint";
        std::string Width = Words == 1 ? "" : std::to_string(Words);
        auto Type = Binary ? "float4" : Snorm ? "snorm float4" :
            Color ? "unorm float4" : Scalar + (Narrow ? "4" : Width);
        bool Texel = View == VK_IMAGE_VIEW_TYPE_MAX_ENUM;
        bool Row = View == VK_IMAGE_VIEW_TYPE_1D;
        bool Volume = View == VK_IMAGE_VIEW_TYPE_3D;
        bool Rows = View == VK_IMAGE_VIEW_TYPE_1D_ARRAY;
        bool CubeArray = View == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        bool Layers = View == VK_IMAGE_VIEW_TYPE_2D_ARRAY || CubeArray ||
            View == VK_IMAGE_VIEW_TYPE_CUBE;
        auto Object = (Texel ? "RWBuffer<" : Row ? "RWTexture1D<" : Volume ?
            "RWTexture3D<" : Rows ? "RWTexture1DArray<" : Layers ?
            "RWTexture2DArray<" : "RWTexture2D<") + Type + ">";
        if (ReplaceAccess(Source, Object + Binding,
            "RWByteAddressBuffer" + Binding) != 1)
        {
            return false;
        }
        // Replace only size queries on this resource. Sampled overloads
        // continue to use the real SRV's dimensions. An array of rows has
        // its layer count in z; a storage cube reports no face dimension.
        auto Size = "YukariImages[" + Id + "]";
        auto Dimension = "YukariDimension" + Id;
        Query = ReplaceAccess(Source, "spvImageSize(" + Name + ", ",
            Dimension + "(") != 0;
        if (Query)
        {
            auto Components = Row || Texel ? "x" : Rows ? "xz" : Volume ||
                View == VK_IMAGE_VIEW_TYPE_2D_ARRAY || CubeArray ? "xyz" : "xy";
            std::string TypeName = Row || Texel ? "uint" :
                ::strlen(Components) == 2 ? "uint2" : "uint3";
            Source.insert(0, TypeName + " " + Dimension + "(out uint Param)\n"
                "{\n    Param = 0u;\n    return " + Size + "." + Components +
                (CubeArray ? " / uint3(1u, 1u, 6u)" : "") + ";\n}\n");
            // Cross emits a shared overload for each RW object type.
            // Remove the definition once, not calls on other resources.
            auto Decl = Source.find(" spvImageSize(" + Object + " Tex,");
            if (Decl != std::string::npos)
            {
                auto Begin = Source.rfind('\n', Decl);
                auto End = Source.find("\n}\n", Decl);
                if (Begin == std::string::npos || End == std::string::npos)
                {
                    return false;
                }
                Source.erase(Begin + 1, End + 2 - Begin);
            }
        }
        auto Prefix = Name + "[";
        for (auto Start = Source.rfind(Prefix); Start != std::string::npos;
            Start = Source.rfind(Prefix))
        {
            auto First = Start + Prefix.size();
            size_t Last = First;
            uint32_t Depth = 1;
            for (; Last < Source.size(); ++Last)
            {
                if (Source[Last] == '[')
                {
                    ++Depth;
                }
                if (Source[Last] == ']' && !--Depth)
                {
                    break;
                }
            }
            if (Last == Source.size())
            {
                return false;
            }
            auto Address = Pixel + "(" +
                Source.substr(First, Last - First) + ")";
            if (!Source.compare(Last, 4, "] = "))
            {
                auto End = Source.find(';', Last);
                if (End == std::string::npos)
                {
                    return false;
                }
                auto Pack = Color || Narrow ? "YukariPack" + Id :
                    std::string(Signed || Float ? "asuint" : "");
                Source.insert(End, Pack.empty() ? ")" : "))");
                Source.replace(Start, Last + 4 - Start,
                    Name + ".Store" + Width + "(" + Address + ", " + Pack +
                    (Pack.empty() ? "" : "("));
            }
            else
            {
                size_t End = Last + 1;
                // Cross repeats the last available component. Vulkan
                // supplies zero for missing color components and one for A.
                if (!Color && !Narrow && Words < 4)
                {
                    auto Swizzle = Words == 2 ? ".xyyy" : ".xxxx";
                    if (!Source.compare(End, 5, Swizzle))
                    {
                        End += 5;
                    }
                    else if (!Source.compare(End, 4, Swizzle, 4))
                    {
                        Source.replace(End, 4, ".xyz");
                    }
                    else if (Words == 1 && !Source.compare(End, 3, ".xx"))
                    {
                        Source.replace(End, 3, ".xy");
                    }
                }
                auto Load = Name + ".Load" + Width + "(" + Address + ")";
                if ((Signed || Float) && !Narrow)
                {
                    Load = (Signed ? "asint(" : "asfloat(") + Load + ")";
                }
                if (Color || Narrow)
                {
                    Load = "YukariUnpack" + Id + "(" + Load + ")";
                }
                else if (Words < 4)
                {
                    Load = Scalar + "4(" + Load +
                        (Words == 2 ? ", 0, 1)" : ", 0, 0, 1)");
                }
                Source.replace(Start, End - Start, Load);
            }
        }
        if (Independent && !Texel)
        {
            ForwardImageStore(Source, Name, Id, Width);
        }
        if (PackedInteger)
        {
            Source.insert(0, "uint4 YukariUnpack" + Id + "(uint Bits)\n{\n"
                "    uint4 V = Bits >> uint4(0u, 10u, 20u, 30u);\n"
                "    return V & uint4(1023u, 1023u, 1023u, 3u);\n}\n"
                "uint YukariPack" + Id + "(uint4 V)\n{\n"
                "    uint4 B = min(V, uint4(1023u, 1023u, 1023u, 3u));\n"
                "    return B.x | (B.y << 10) | (B.z << 20) | (B.w << 30);\n"
                "}\n");
        }
        else if (Narrow)
        {
            bool Half = Words == 2;
            auto Split = Half ?
                "Bits.xxyy >> uint4(0u, 16u, 0u, 16u)" :
                "Bits >> uint4(0u, 8u, 16u, 24u)";
            auto Mask = Half ? "65535u" : "255u";
            auto Shift = Half ? "16u" : "24u";
            auto Channel = Signed ? std::string("asint(B << ") + Shift +
                ") >> " + Shift : std::string("B & ") + Mask;
            auto Clamp = Signed ? (Half ? "asuint(clamp(V, -32768, 32767))" :
                "asuint(clamp(V, -128, 127))") :
                (Half ? "min(V, 65535u)" : "min(V, 255u)");
            auto Join = Half ? "B.xz | (B.yw << 16u)" :
                "B.x | (B.y << 8u) | (B.z << 16u) | (B.w << 24u)";
            Source.insert(0, Type + " YukariUnpack" + Id + "(uint" + Width +
                " Bits)\n{\n    uint4 B = " + Split + ";\n    return " +
                Channel + ";\n}\nuint" + Width + " YukariPack" + Id + "(" +
                Type + " V)\n{\n    uint4 B = " + Clamp + " & " + Mask +
                ";\n    return " + Join + ";\n}\n");
        }
        else if (Binary)
        {
            // The same conversion also handles packed workgroup halves.
            auto Pack = "YukariToHalf" + Id;
            auto Read = "YukariFromHalf" + Id;
            Source.insert(0, "uint " + Pack + "(float2 value)\n{\n    " +
                HalfPackBody + "\n    return Packed.x | (Packed.y << 16u);\n}"
                "\nfloat2 " + Read + "(uint value)\n" + HalfUnpackBody +
                "\nfloat4 YukariUnpack" + Id + "(uint2 B)\n{\n"
                "    return float4(" + Read + "(B.x), " + Read + "(B.y));\n}"
                "\nuint2 YukariPack" + Id + "(float4 V)\n{\n"
                "    return uint2(" + Pack + "(V.xy), " + Pack + "(V.zw));\n"
                "}\n");
        }
        else if (Snorm)
        {
            Source.insert(0, "float4 YukariUnpack" + Id + "(uint Bits)\n{\n"
                "    uint4 V = Bits << uint4(24u, 16u, 8u, 0u);\n"
                "    return max(-1.0f, float4(asint(V) >> 24u) / 127.0f);\n"
                "}\nuint YukariPack" + Id + "(float4 V)\n{\n"
                "    float4 F = clamp(V, -1.0f, 1.0f) * 127.0f;\n"
                "    uint4 B = asuint(int4(round(F))) & 255u;\n"
                "    return B.x | (B.y << 8) | (B.z << 16) | (B.w << 24);\n"
                "}\n");
        }
        else if (Packed)
        {
            Source.insert(0, "float4 YukariUnpack" + Id + "(uint Bits)\n{\n"
                "    uint4 V = Bits >> uint4(0u, 10u, 20u, 30u);\n"
                "    uint4 M = uint4(1023u, 1023u, 1023u, 3u);\n"
                "    return float4(V & M) / float4(M);\n}\n"
                "uint YukariPack" + Id + "(float4 V)\n{\n"
                "    float4 M = float4(1023.0f, 1023.0f, 1023.0f, 3.0f);\n"
                "    uint4 B = uint4(round(saturate(V) * M));\n"
                "    return B.x | (B.y << 10) | (B.z << 20) | (B.w << 30);\n"
                "}\n");
        }
        else if (Color)
        {
            Source.insert(0, "float4 YukariUnpack" + Id + "(uint Bits)\n{\n"
                "    uint4 V = Bits >> uint4(0u, 8u, 16u, 24u);\n"
                "    return float4(V & 255u) / 255.0f;\n}\n"
                "uint YukariPack" + Id + "(float4 V)\n{\n"
                "    uint4 B = uint4(round(saturate(V) * 255.0f));\n"
                "    return B.x | (B.y << 8) | (B.z << 16) | (B.w << 24);\n"
                "}\n");
        }
        auto Coordinate = Volume || Layers ? "int3" : Row || Texel ?
            "int" : "int2";
        auto Args = Volume || Layers ? "Position" : Row || Texel ?
            "Position, 0, 0" : Rows ? "Position.x, 0, Position.y" :
            "Position, 0";
        Source.insert(0, "uint " + Pixel + "(" + Coordinate + " Position)\n{\n"
            "    uint4 Size = " + Size + ";\n"
            "    uint3 P = uint3(" + Args + ");\n"
            "    if (any(P >= Size.xyz)) return 0xfffffff0u;\n"
            "    return ((P.x + Size.x * P.y) * " + std::to_string(Words) +
            "u + Size.w * P.z) * 4u;\n}\n");
        return true;
    }

    inline bool MultipleWriters(std::string const& Source, uint32_t Count)
    {
        uint32_t Writers = 0;
        for (uint32_t N = 0; N < Count; ++N)
        {
            auto Store = "YukariBinding" + std::to_string(N) + ".Store";
            Writers += Source.find(Store) != std::string::npos;
        }
        return Writers > 1;
    }

    // FXC diagnoses concurrent scalar initialization even when all lanes
    // store the same literal immediately before a workgroup rendezvous.
    // Elect one writer only for an unconditional store in the entry block.
    inline bool NativeBarriers(std::string& Source, bool StorageFence)
    {
        // A separate DeviceMemoryBarrier followed by a shared-only sync
        // need not make other lanes' UAV stores visible on WARP. Include
        // the UAV fence in the rendezvous, also inside nested blocks.
        if (StorageFence)
        {
            ReplaceAccess(Source, "GroupMemoryBarrierWithGroupSync();",
                "AllMemoryBarrierWithGroupSync();");
        }
        auto Start = Source.find("void comp_main()\n{\n");
        if (Start == std::string::npos)
        {
            return false;
        }
        auto Body = Start + sizeof("void comp_main()\n{\n") - 1;
        std::string Initialize;
        size_t Pos = 0;
        while ((Pos = Source.find("groupshared ", Pos)) < Start)
        {
            Pos += sizeof("groupshared ") - 1;
            auto End = Source.find(';', Pos);
            auto Type = Source.substr(Pos, Source.find(' ', Pos) - Pos);
            if ((Type != "uint" && Type != "int") || End >= Start)
            {
                continue;
            }
            Pos += Type.size() + 1;
            auto Name = Source.substr(Pos, End - Pos);
            if (Name.find_first_of("[ =") != std::string::npos)
            {
                continue;
            }
            auto Assignment = "\n    " + Name + " = ";
            auto Store = Source.find(Assignment, Body - 1);
            if (Store < Source.find_first_of("{}", Body))
            {
                auto Value = Store + Assignment.size();
                auto Stop = Source.find_first_not_of("0123456789", Value);
                std::string Sync = StorageFence ?
                    ";\n    AllMemoryBarrierWithGroupSync();" :
                    ";\n    GroupMemoryBarrierWithGroupSync();";
                if (Stop > Value && Stop < Source.size() &&
                    !Source.compare(Stop + (Source[Stop] == 'u'),
                        Sync.size(), Sync))
                {
                    Source.insert(Store + 5, "if (YukariFirst) ");
                }
            }
            else if (Source.find("InterlockedExchange(" + Name + ", ", Body)
                != std::string::npos)
            {
                // InterlockedExchange also reads the old value. Give the
                // otherwise undefined initial value a single writer (X4000).
                Initialize += "        " + Name + " = 0;\n";
            }
        }
        if (!Initialize.empty())
        {
            Source.insert(Body, "    if (YukariFirst)\n    {\n" + Initialize +
                "    }\n    GroupMemoryBarrierWithGroupSync();\n");
        }
        Source.insert(Start + sizeof("void comp_main(") - 1,
            "bool YukariFirst");
        return true;
    }

    // SM4 cannot dynamically index a descriptor array. Give each page
    // a fixed register and select by the descriptor-relative element,
    // including individual vector components crossing a page boundary.
    inline std::string StorageReader(
        std::string const& Data,
        uint32_t Slot,
        ResourceSlot const& Resource)
    {
        auto Reader = "uint " + Data + "Element(uint I)\n{\n";
        if (Resource.Image)
        {
            return Reader + "    return " + Data + "[I];\n}\n";
        }
        std::string Pages;
        Reader += "    uint Value = 0u;\n";
        auto Elements = PartBytes / (Resource.Half ? 2u : 4u);
        for (uint32_t Page = 0; Page < StoragePages; ++Page)
        {
            auto Name = Data;
            if (Page)
            {
                Name += "Page" + std::to_string(Page);
                Pages += "Buffer<uint> " + Name + " : register(t" +
                    std::to_string(PageSlot(Slot, Page)) + ");\n";
            }
            Reader += Page ? "    else if (I < " : "    [branch] if (I < ";
            Reader += std::to_string((Page + 1) * Elements) + "u)\n    {\n"
                "        Value = " + Name + "[I - " +
                std::to_string(Page * Elements) + "u];\n    }\n";
        }
        return Pages + Reader + "    return Value;\n}\n";
    }

    inline bool LowerBufferAccess(
        std::string& Source,
        ResourceSlot const* Slots,
        uint32_t Count,
        VkPipeline_T& Pipeline,
        bool Independent,
        bool Graphics = false)
    {
        // Replay complete producers once per disjoint output. For ordered
        // programs the whole batch, including the private journal, runs
        // from the same immutable inputs on each pass.
        if (!Pipeline.NativeGroups && Independent && Count > 1 &&
            Source.find(".Interlocked") == std::string::npos)
        {
            Pipeline.MaskedStores = MultipleWriters(Source, Count);
        }
        // Leave room for the shader's own immediate constants. Each row
        // uses at most two four-component immediate constant registers.
        uint32_t LiteralBudget = !Graphics && !Pipeline.Ordered &&
            !Pipeline.WordImages && (Independent || Pipeline.NativeGroups) &&
            Source.find("YukariLocations") == std::string::npos &&
            Source.find("YukariValues") == std::string::npos &&
            Source.find("YukariRow") == std::string::npos ? 1536u : 0u;
        std::string Prefix;
        for (uint32_t Index = 0; Index < Count; ++Index)
        {
            auto Name = "YukariBinding" + std::to_string(Index);
            auto Declaration = "RWByteAddressBuffer " + Name +
                " : register(u" + std::to_string(Index) + ");";
            auto Start = Source.find(Declaration);
            if (Start == std::string::npos)
            {
                return false;
            }
            std::string Coherent = "globallycoherent ";
            if (Start >= Coherent.size() &&
                !Source.compare(Start - Coherent.size(), Coherent.size(),
                    Coherent))
            {
                Start -= Coherent.size();
                Declaration = Coherent + Declaration;
            }
            Source.erase(Start, Declaration.size());
            bool Writer = Source.find(Name + ".Store") != std::string::npos ||
                Source.find(Name + ".Interlocked") != std::string::npos;
            if (Writer && LiteralBudget && !Slots[Index].Half)
            {
                FoldStoreRuns(Source, Name, LiteralBudget);
            }
            if (Pipeline.NativeGroups && Writer)
            {
                // A raw UAV is exactly the view, not the backing allocation.
                // Keep loads, stores and atomics on that same resource.
                if (Pipeline.Storage)
                {
                    if (Pipeline.AliasCount >= 7)
                    {
                        return false;
                    }
                    Pipeline.Aliases[Pipeline.AliasCount++] = Slots[Index];
                }
                else
                {
                    Pipeline.Storage = true;
                    Pipeline.Output = Slots[Index];
                }
                auto Id = std::to_string(Pipeline.AliasCount);
                auto View = "YukariUav" + Id;
                ReplaceAccess(Source, Name + ".", View + ".");
                Prefix += "globallycoherent RWByteAddressBuffer " + View +
                    " : register(u" + Id + ");\n";
                continue;
            }
            if (Source.find(Name + ".Load") != std::string::npos ||
                Source.find(Name + ".GetDimensions") != std::string::npos)
            {
                auto Slot = Pipeline.InputCount;
                if (Graphics)
                {
                    for (uint32_t N = 0; N < Pipeline.InputCount; ++N)
                    {
                        auto const& Bound = Pipeline.Inputs[N];
                        if (Bound.Set == Slots[Index].Set &&
                            Bound.Binding == Slots[Index].Binding &&
                            Bound.Element == Slots[Index].Element &&
                            Bound.Half == Slots[Index].Half)
                        {
                            Slot = N;
                            break;
                        }
                    }
                    if (Slot >= BindingCount)
                    {
                        return false;
                    }
                }
                if (Slot == Pipeline.InputCount)
                {
                    Pipeline.Inputs[Pipeline.InputCount++] = Slots[Index];
                }
                auto Number = std::to_string(Slot + (Graphics ? FirstRead : 0));
                auto Data = "YukariData" + Number;
                Prefix += "Buffer<uint> " + Data + " : register(t" +
                    Number + ");\n";
                Prefix += StorageReader(Data, Slot, Slots[Index]);
                for (uint32_t N = 1; N <= 4; ++N)
                {
                    std::string Width = N == 1 ? "" : std::to_string(N);
                    auto Load = Data + "Read" + Width;
                    if (!ReplaceAccess(Source, Name + ".Load" + Width + "(",
                        Load + "("))
                    {
                        continue;
                    }
                    if (Slots[Index].Half)
                    {
                        if (N != 1)
                        {
                            return false;
                        }
                        Prefix += "uint " + Load + "(uint I) { return " +
                            Data + "Element(I); }\n";
                        continue;
                    }
                    Prefix += "uint" + Width + " " + Load +
                        "(uint Off) { uint I = Off >> 2; return uint" +
                        Width + "(" + Data + "Element(I)";
                    for (uint32_t K = 1; K < N; ++K)
                    {
                        Prefix += ", " + Data + "Element(I+" +
                            std::to_string(K) + "u)";
                    }
                    Prefix += "); }\n";
                }
                if (ReplaceAccess(Source, Name + ".GetDimensions(",
                    Data + "Size("))
                {
                    Pipeline.BufferInfo = true;
                    auto Size = Graphics ? "YukariStorageSizes[" +
                        std::to_string(Slot) + "]" :
                        "YukariBytes[" + std::to_string(Slot / 4) +
                        "][" + std::to_string(Slot % 4) + "]";
                    // Half arrays have unit stride after IndexArrays. Cross
                    // must see the length in elements, not in physical bytes.
                    if (Slots[Index].Half)
                    {
                        Size += " / 2u";
                    }
                    Prefix += "void " + Data + "Size(out uint Bytes) { "
                        "Bytes = " + Size + "; }\n";
                }
            }
            if (Writer)
            {
                if (Graphics)
                {
                    return false;
                }
                if (Pipeline.Storage)
                {
                    Pipeline.Aliases[Pipeline.AliasCount++] = Slots[Index];
                }
                else
                {
                    Pipeline.Storage = true;
                    Pipeline.Output = Slots[Index];
                }
                std::string Guard;
                if (Pipeline.MaskedStores)
                {
                    auto Bit = std::to_string(1u << Pipeline.AliasCount);
                    Guard = "if ((YukariOutputMask & " + Bit + "u) != 0u) ";
                }
                if (Slots[Index].Half)
                {
                    Pipeline.Lanes = std::max(Pipeline.Lanes, 2u);
                    ReplaceAccess(Source, Name + ".Store(",
                        Guard + "YukariHalfLane(");
                }
                else if (Pipeline.MaskedStores)
                {
                    ReplaceAccess(Source, Name + ".Store",
                        Guard + "YukariOutput.Store");
                }
                else
                {
                    ReplaceAccess(Source, Name + ".", "YukariOutput.");
                }
            }
        }
        if (Source.find("YukariBinding") != std::string::npos)
        {
            return false;
        }
        if (Graphics || Pipeline.NativeGroups)
        {
            if (Graphics && Pipeline.BufferInfo)
            {
                Prefix.insert(
                    0,
                    "Buffer<uint> YukariStorageSizes : register(t" +
                    std::to_string(StorageSizeSlot) + ");\n");
            }
            Source.insert(0, Prefix);
            return true;
        }
        for (;;)
        {
            auto Start = Source.find("YukariOutput.Interlocked");
            if (Start == std::string::npos)
            {
                break;
            }
            if (!LaneUpdate().Lower(Source, Start, Pipeline))
            {
                Trace("Unsupported atomic storage update");
                return false;
            }
        }
        if (Pipeline.Storage)
        {
            Prefix += "RWByteAddressBuffer YukariOutput : register(u0);\n";
        }
        LowerVectorUpdates(Source);
        LowerVectorReads(Source);
        Pipeline.BufferInfo |= Pipeline.MaskedStores;
        Source.insert(0, Prefix);
        return true;
    }
}
