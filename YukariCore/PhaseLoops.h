/*
 * PROJECT:    Yukari
 * FILE:       PhaseLoops.h
 * PURPOSE:    Schedule converged workgroup loops on one SM4 invocation
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "GroupPhases.h"
#include <unordered_map>

namespace Yukari::GroupPhases
{
    // Split a structured loop nest at its barriers. A uniform loop stays
    // outside the lane loop: every lane finishes the preceding phase before
    // any lane enters the next. Shared arrays belong to the group. Private
    // arrays get a leading lane dimension; scalar temporaries are confined
    // to a phase except for immutable quotients/remainders of the lane ID.
    class PhaseLoops
    {
    private:
        std::string m_Head;
        std::string m_Prefix;
        std::string m_Arrays;
        std::string m_Lane;
        std::string m_Lanes;
        std::string m_Result;
        uint32_t m_Barriers = 0;
        std::unordered_map<std::string, uint32_t> m_Bounds;

        bool Uniform(std::string const& Name) const
        {
            auto Type = "const uint " + Name + " = ";
            return Identifier(Name) && (this->m_Head.find("static " + Type) !=
                std::string::npos || this->m_Prefix.find(Type) !=
                std::string::npos);
        }

        bool UniformDivisor(std::string const& Expression) const
        {
            if (this->Uniform(Expression))
            {
                return true;
            }
            // LowerArithmetic guards unsigned division and remainder. Keep
            // the guard and require the same uniform operand on both sides.
            auto End = Expression.find(' ');
            if (End == std::string::npos || End <= 2)
            {
                return false;
            }
            auto Name = Expression.substr(2, End - 2);
            return this->Uniform(Name) &&
                Expression == "((" + Name + " == 0u) ? 1u : " + Name + ")";
        }

        bool PrivateArray(std::string& Code, std::string const& Type)
        {
            auto Prefix = "\n    " + Type + " ";
            auto Start = Code.find(Prefix);
            if (Start == std::string::npos)
            {
                return false;
            }
            auto First = Start + Prefix.size();
            auto Left = Code.find('[', First);
            auto Last = Code.find(';', First);
            auto Name = Code.substr(First, Left - First);
            if (Left >= Last || Last == std::string::npos ||
                !Identifier(Name) || Code[Last - 1] != ']' ||
                Code.find_first_of(" =", Left) < Last ||
                FindName(Code, Name) != First)
            {
                return false;
            }
            this->m_Arrays += Prefix + Name + "[" + this->m_Lanes + "]" +
                Code.substr(Left, Last + 1 - Left);
            Code.erase(Start, Last + 1 - Start);
            auto Index = "[" + this->m_Lane + "]";
            while ((Start = FindName(Code, Name, Start)) != std::string::npos)
            {
                Start += Name.size();
                if (Code[Start] != '[')
                {
                    return false;
                }
                Code.insert(Start, Index);
                Start += Index.size();
            }
            return true;
        }

        // Only the X lane varies. Both early exits and all loop trip counts
        // must depend solely on constants, group IDs and push data.
        bool Prefix(std::string& Body)
        {
            auto End = Body.find("\n    float4 ");
            if (End == std::string::npos)
            {
                return false;
            }
            auto Text = Body.substr(0, End);
            Body.erase(0, End);
            auto Local = Text.find(" = gl_LocalInvocationID.x;");
            auto Decl = Text.rfind("\n    uint ", Local);
            if (Local == std::string::npos || Decl >= Local)
            {
                return false;
            }
            this->m_Lane = Text.substr(Decl + 10, Local - Decl - 10);
            if (!Identifier(this->m_Lane) || ReplaceAccess(Text,
                "\n    uint " + this->m_Lane + " = gl_LocalInvocationID.x;",
                "") != 1 || FindName(Text, this->m_Lane) != std::string::npos)
            {
                return false;
            }
            ReplaceAccess(Text, "gl_GlobalInvocationID.z", "gl_WorkGroupID.z");
            if (Text.find("gl_Local") != std::string::npos ||
                Text.find("gl_Global") != std::string::npos ||
                Text.find("YukariData") != std::string::npos ||
                Text.find("YukariShared") != std::string::npos ||
                Text.find("Barrier") != std::string::npos || WritesOutput(Text))
            {
                return false;
            }
            while (!Text.empty())
            {
                auto EndLine = Text.find('\n', 1);
                auto Line = Text.substr(0, EndLine);
                Text.erase(0, EndLine);
                if (!Line.compare(0, 9, "\n    if ("))
                {
                    std::string Exit = "\n    {\n        return;\n    }";
                    if (Text.compare(0, Exit.size(), Exit))
                    {
                        return false;
                    }
                    Text.erase(0, Exit.size());
                    this->m_Prefix += Line + Exit;
                }
                else if ((!Line.compare(0, 10, "\n    uint ") ||
                    !Line.compare(0, 9, "\n    int ") ||
                    !Line.compare(0, 10, "\n    bool ")) && Line.back() == ';')
                {
                    this->m_Prefix += "\n    const " + Line.substr(5);
                }
                else
                {
                    return false;
                }
            }
            return true;
        }

        // FXC cannot unroll a lane-relative load inside a dynamic lane
        // loop. For a proven single stripe use its original guard and
        // index. Keep larger ordinary constant loops rolled to avoid
        // duplicating the entire consumer for each output component.
        bool LaneLoops(std::string& Code)
        {
            std::string Begin = "for (uint ";
            size_t Next = 0;
            while ((Next = Code.find(Begin, Next)) != std::string::npos)
            {
                auto First = Next + Begin.size();
                auto Equal = Code.find(" = ", First);
                auto End = Code.find(';', First);
                auto Last = Code.find(';', End + 1);
                auto Right = Code.find(')', Last);
                auto Name = Code.substr(First, Equal - First);
                auto Test = "; " + Name + " < ";
                if (Equal >= End || Last == std::string::npos ||
                    Right == std::string::npos || !Identifier(Name) ||
                    Code.compare(End, Test.size(), Test))
                {
                    return false;
                }
                auto Initial = Code.substr(Equal + 3, End - Equal - 3);
                auto Limit = Code.substr(End + Test.size(),
                    Last - End - Test.size());
                auto Step = Code.substr(Last, Right - Last);
                auto Bound = this->m_Bounds.find(Limit);
                if (Bound == this->m_Bounds.end())
                {
                    return false;
                }
                auto Before = Code.find_last_not_of(" \n", Next - 1);
                if (Next && Before != std::string::npos && Before >= 7 &&
                    !Code.compare(Before - 7, 8, "[unroll]"))
                {
                    Next = Before - 7;
                }
                std::string Loop;
                if (Initial == "0u" && Step == "; " + Name + "++")
                {
                    Loop = Bound->second > 1 ? "[loop] " : "[unroll] ";
                    Loop += Code.substr(First - Begin.size(),
                        Right + 1 - First + Begin.size());
                }
                else
                {
                    auto Add = "; " + Name + " += ";
                    if (Step.compare(0, Add.size(), Add) ||
                        !Identifier(Initial))
                    {
                        return false;
                    }
                    auto Stride = this->m_Bounds.find(Step.substr(Add.size()));
                    if (Stride == this->m_Bounds.end() || !Stride->second ||
                        Bound->second > Stride->second ||
                        Stride->second > UINT32_MAX - Bound->second)
                    {
                        return false;
                    }
                    auto Open = Code.find_first_not_of(" \n", Right + 1);
                    if (Open == std::string::npos || Code[Open] != '{')
                    {
                        return false;
                    }
                    Right = Open;
                    Loop = "if (" + Initial + " < " + Limit + ")\n    {\n"
                        "    const uint " + Name + " = " + Initial + ";";
                }
                Code.replace(Next, Right + 1 - Next, Loop);
                Next += Loop.size();
            }
            return true;
        }

        bool Phase(std::string Code, std::string& Locals)
        {
            auto const& Lane = this->m_Lane;
            auto Start = Code.find_first_not_of(" \n");
            if (Start == std::string::npos)
            {
                return true;
            }
            while (!Code.compare(Start, 5, "uint "))
            {
                auto End = Code.find(';', Start);
                auto Equal = Code.find(" = ", Start);
                if (End == std::string::npos || Equal >= End ||
                    !Identifier(Code.substr(Start + 5, Equal - Start - 5)))
                {
                    return false;
                }
                auto Value = Equal + 3;
                if (Code.compare(Value, Lane.size() + 3, Lane + " / ") &&
                    Code.compare(Value, Lane.size() + 3, Lane + " % "))
                {
                    return false;
                }
                Value += Lane.size() + 3;
                if (!this->UniformDivisor(Code.substr(Value, End - Value)))
                {
                    return false;
                }
                Locals += "\n    const " + Code.substr(Start, End + 1 - Start);
                Start = Code.find_first_not_of(" \n", End + 1);
                if (Start == std::string::npos)
                {
                    return true;
                }
            }
            if (!this->LaneLoops(Code))
            {
                return false;
            }
            this->m_Result += "\n    {\n    [loop] for (uint YukariWorker = 0u;"
                " YukariWorker < " + this->m_Lanes + "u; ++YukariWorker)\n    {"
                "\n    const uint " + Lane + " = YukariWorker;" + Locals +
                "\n    " + Code.substr(Start) + "\n    }\n    }";
            return true;
        }

        // Accept only induction on a uniform unsigned limit or a halving
        // stride. Make the original counter read-only inside the loop.
        bool Loop(std::string const& Header, uint32_t Depth)
        {
            auto Begin = Header.find("for (uint ");
            auto Equal = Header.find(" = ");
            if (Begin == std::string::npos || Equal == std::string::npos ||
                Equal <= Begin + 10 ||
                Header.find_first_not_of(" \n") != Begin)
            {
                return false;
            }
            auto Name = Header.substr(Begin + 10, Equal - Begin - 10);
            if (!Identifier(Name))
            {
                return false;
            }
            auto Step = "YukariStep" + std::to_string(Depth);
            auto First = Equal + 3;
            auto End = Header.find(';', First);
            if (End == std::string::npos)
            {
                return false;
            }
            auto Initial = Header.substr(First, End - First);
            std::string Control;
            std::string Hint = "[loop] ";
            if (Initial == "0u")
            {
                auto Test = "; " + Name + " < ";
                First = End + Test.size();
                if (Header.compare(End, Test.size(), Test))
                {
                    return false;
                }
                End = Header.find(';', First);
                auto Limit = Header.substr(First, End - First);
                if (End == std::string::npos || !this->Uniform(Limit) ||
                    Header.substr(End, Header.find('\n', End) - End) !=
                        "; " + Name + "++)")
                {
                    return false;
                }
                auto Bound = this->m_Bounds.find(Limit);
                if (Bound != this->m_Bounds.end() && Bound->second <= 1)
                {
                    Hint = "[unroll] ";
                }
                Control = "0u; " + Step + " < " + Limit + "; ++" + Step;
            }
            else if (this->Uniform(Initial) &&
                Header.substr(End, Header.find('\n', End) - End) ==
                    "; " + Name + " > 0u; " + Name + " = " + Name +
                    " >> uint(1))")
            {
                Control = Initial + "; " + Step + " > 0u; " + Step + " >>= 1u";
            }
            else
            {
                return false;
            }
            this->m_Result += "\n    {\n    " + Hint + "for (uint " + Step +
                " = " + Control +
                ")\n    {\n    const uint " + Name + " = " + Step + ";";
            return true;
        }

        bool Schedule(std::string const& Code, std::string Locals,
            uint32_t Depth)
        {
            if (Depth > 4 || (Depth && WritesOutput(Code)))
            {
                return false;
            }
            size_t Start = 0;
            for (size_t N = 0;;)
            {
                auto First = Code.find_first_not_of(" \n", N);
                if (First == std::string::npos)
                {
                    return this->Phase(Code.substr(Start), Locals);
                }
                std::string Sync = "GroupMemoryBarrierWithGroupSync();";
                if (!Code.compare(First, Sync.size(), Sync))
                {
                    if (!this->Phase(Code.substr(Start, First - Start), Locals))
                    {
                        return false;
                    }
                    ++this->m_Barriers;
                    Start = N = First + Sync.size();
                    continue;
                }
                auto Statement = First;
                if (!Code.compare(First, 8, "[unroll]"))
                {
                    First = Code.find_first_not_of(" \n", First + 8);
                    if (First == std::string::npos || Code.compare(First, 5,
                        "for ("))
                    {
                        return false;
                    }
                }
                auto Open = Code.find_first_of(";{", First);
                if (Open == std::string::npos)
                {
                    return false;
                }
                if (!Code.compare(First, 5, "for ("))
                {
                    Open = Code.find('{', First);
                    if (Open == std::string::npos)
                    {
                        return false;
                    }
                }
                if (Code[Open] == ';')
                {
                    N = Open + 1;
                    continue;
                }
                auto End = Close(Code, Open);
                if (End == std::string::npos)
                {
                    return false;
                }
                if (Code.find("Barrier", Open) < End)
                {
                    if (!this->Phase(Code.substr(Start, Statement - Start),
                        Locals) ||
                        !this->Loop(Code.substr(First, Open - First), Depth) ||
                        !this->Schedule(Code.substr(Open + 1, End - Open - 1),
                            Locals, Depth + 1))
                    {
                        return false;
                    }
                    this->m_Result += "\n    }\n    }";
                    Start = End + 1;
                }
                N = End + 1;
            }
        }

    public:
        bool Lower(
            std::string& Source,
            VkPipeline_T const& Pipeline,
            spirv_cross::CompilerHLSL const& Compiler,
            uint32_t const* Words,
            size_t Count)
        {
            if (!Pipeline.GroupId || !Pipeline.GlobalId || !Pipeline.LocalId ||
                Pipeline.LocalIndex || Pipeline.LocalSizeY != 1 ||
                Pipeline.LocalSizeZ != 1 || Pipeline.LocalSizeX < 2 ||
                Pipeline.Lanes != 1 ||
                Source.find("inout ") != std::string::npos ||
                Source.find("YukariWorker") != std::string::npos ||
                Source.find("YukariStep") != std::string::npos)
            {
                return false;
            }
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
            this->m_Head = Source.substr(0, Start);
            auto Body = Source.substr(Start + Entry.size(),
                End - Start - Entry.size());
            this->m_Lanes = std::to_string(Pipeline.LocalSizeX);
            if (!this->Prefix(Body) || !this->PrivateArray(Body, "float4") ||
                !this->PrivateArray(Body, "float") ||
                Body.find("gl_") != std::string::npos ||
                Body.find("return") != std::string::npos ||
                Body.find("break;") != std::string::npos ||
                Body.find("continue;") != std::string::npos)
            {
                return false;
            }
            auto& Head = this->m_Head;
            size_t Position;
            while ((Position = Head.find("groupshared ")) != std::string::npos)
            {
                auto Last = Head.find(';', Position);
                if (Last == std::string::npos)
                {
                    return false;
                }
                auto Decl = Head.substr(Position + 12, Last - Position - 11);
                if ((Decl.compare(0, 18, "float YukariShared") &&
                    Decl.compare(0, 18, "uint4 YukariShared")) ||
                    Decl.find('[') == std::string::npos || Decl.back() != ';')
                {
                    return false;
                }
                Head.erase(Position, Last - Position + 1);
                this->m_Arrays += "\n    " + Decl;
            }
            if (Head.find("YukariShared") != std::string::npos ||
                Head.find("Barrier") != std::string::npos || WritesOutput(Head))
            {
                return false;
            }
            // Prepare already validated instruction extents and scopes.
            // Match the declarations from this particular specialization.
            uint32_t Barriers = 0;
            for (size_t N = 5; N < Count; N += Words[N] >> 16)
            {
                auto Op = static_cast<spv::Op>(Words[N] & 0xffff);
                if (Op == spv::OpControlBarrier)
                {
                    ++Barriers;
                }
                if (Op == spv::OpFunctionCall || (Op >= spv::OpAtomicLoad &&
                    Op <= spv::OpAtomicXor))
                {
                    return false;
                }
                if (Op != spv::OpSpecConstant && Op != spv::OpSpecConstantOp)
                {
                    continue;
                }
                auto Id = Words[N + 2];
                auto Name = Compiler.get_name(Id);
                if (Name.empty())
                {
                    Name = Compiler.get_fallback_name(Id);
                }
                if (Head.find("static const uint " + Name + " = ") !=
                    std::string::npos && !this->m_Bounds.emplace(Name,
                        Compiler.evaluate_constant_u32(Id)).second)
                {
                    return false;
                }
            }
            // Keep all external writes in the terminal, barrier-free phase.
            auto Last = Body.rfind("Barrier");
            if (Last == std::string::npos || WritesOutput(Body.substr(0, Last)))
            {
                return false;
            }
            ReplaceAccess(Body, "[loop]", "");
            if (!this->Schedule(Body, {}, 0) || this->m_Barriers != Barriers ||
                this->m_Result.find("Barrier") != std::string::npos)
            {
                return false;
            }
            Source = Head + Entry + this->m_Prefix + this->m_Arrays +
                this->m_Result + "\n" + Source.substr(End);
            Trace("SM4 workgroup loop phases lanes=%u barriers=%u",
                Pipeline.LocalSizeX, this->m_Barriers);
            return true;
        }
    };
}
