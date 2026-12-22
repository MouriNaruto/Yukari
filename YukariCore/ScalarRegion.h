/*
 * PROJECT:    Yukari
 * FILE:       ScalarRegion.h
 * PURPOSE:    Flatten deeply nested scalar control flow for SM4 and SM5
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "LoopRanges.h"
#include <algorithm>
#include <string>
#include <vector>

namespace Yukari::FragmentLoops
{
    // Deeply nested loops can exceed the DXBC control stack. For regions
    // consisting entirely of scalar Phi copies, increments, comparisons
    // and structured branches, encode the edges in an immediate constant
    // array. One GPU loop runs until the original region exit. No host
    // evaluation, instruction budget or estimated iteration count.
    class ScalarRegion
    {
        struct Register
        {
            Text Name;
            bool Local;
            bool Written;
            bool Boolean;
        };
        struct Instruction
        {
            // D >= 0: register D = S + K. Otherwise branch to Next when
            // S < K and to ~D when false. Register zero stays zero.
            int D, S, K, Next;
        };
        Text Prefix;
        Text Rest;
        std::vector<Register> Registers{ { "0", true, false, false } };
        std::vector<Instruction> Code;
        uint32_t Depth = 0;

        int Here() const
        {
            return static_cast<int>(Code.size()) + 1;
        }

        Text Line(bool Consume = true)
        {
            auto At = Rest.find_first_not_of(" \t\n");
            auto End = Rest.find('\n', At);
            if (End == Text::npos)
            {
                return {};
            }
            auto Result = Rest.substr(At, End - At);
            if (Consume)
            {
                Rest.remove_prefix(End + 1);
            }
            return Result;
        }

        static bool Literal(Text Value, int& Number)
        {
            auto End = Value.data() + Value.size();
            auto Parsed = std::from_chars(Value.data(), End, Number);
            return Parsed.ec == std::errc() && Parsed.ptr == End;
        }

        int Slot(Text Name, bool Declare = false, bool Boolean = false)
        {
            for (size_t I = 1; I < Registers.size(); ++I)
            {
                if (Registers[I].Name == Name)
                {
                    return Declare ? -1 : static_cast<int>(I);
                }
            }
            if (Registers.size() >= 512 || !Token(Name))
            {
                return -1;
            }
            std::string Tail = " " + std::string(Name) + " = ";
            bool Input = Prefix.find(" bool" + Tail) != Text::npos;
            bool Integer = Prefix.find(" int" + Tail) != Text::npos;
            if (Declare == (Input || Integer))
            {
                return -1;
            }
            Registers.push_back({ Name, Declare, false, Boolean || Input });
            return static_cast<int>(Registers.size()) - 1;
        }

        bool Assign(Text Value)
        {
            if (!Value.ends_with(';'))
            {
                return false;
            }
            Value.remove_suffix(1);
            bool Boolean = Value.starts_with("bool ");
            bool Declare = Boolean || Value.starts_with("int ");
            if (Declare)
            {
                Value.remove_prefix(Boolean ? 5 : 4);
            }
            bool Increment = !Declare && Value.ends_with("++");
            auto Add = Value.find(" += ");
            auto End = Increment ? Value.size() - 2 :
                Add != Text::npos ? Add : Value.find(" = ");
            if (End == Text::npos)
            {
                return false;
            }
            int D = Slot(Value.substr(0, End), Declare, Boolean);
            if (D < 0)
            {
                return false;
            }
            Registers[D].Written = true;
            int S = 0, K = 0;
            if (Increment || Add != Text::npos)
            {
                S = D;
                K = 1;
                if (!Increment && !Literal(Value.substr(Add + 4), K))
                {
                    return false;
                }
            }
            else
            {
                auto Expr = Value.substr(End + 3);
                if (Expr == "true" || Expr == "false")
                {
                    K = Expr == "true";
                }
                else if (!Literal(Expr, K))
                {
                    auto Plus = Expr.find(" + ");
                    S = Slot(Expr.substr(0, Plus));
                    if (S < 0 || (Plus != Text::npos &&
                        !Literal(Expr.substr(Plus + 3), K)))
                    {
                        return false;
                    }
                }
            }
            Code.push_back({ D, S, K, Here() + 1 });
            return true;
        }

        bool Condition(Text Test)
        {
            if (Test.starts_with('(') && Test.ends_with(')'))
            {
                Test.remove_prefix(1);
                Test.remove_suffix(1);
            }
            auto Less = Test.find(" < ");
            int K = 0;
            if (Less != Text::npos && Literal(Test.substr(Less + 3), K))
            {
                int S = Slot(Test.substr(0, Less));
                if (S < 0)
                {
                    return false;
                }
                Code.push_back({ -1, S, K, Here() + 1 });
                return true;
            }
            int S = Slot(Test);
            if (S < 0)
            {
                // A comparison of fragment coordinates against a literal
                // is invariant throughout this integer-only region.
                if (!Test.starts_with("gl_FragCoord.") || Test.size() < 18 ||
                    Test.substr(14, 3) != " < " || Registers.size() >= 512 ||
                    Test.substr(17).find_first_not_of("0123456789.f-") !=
                        Text::npos)
                {
                    return false;
                }
                S = static_cast<int>(Registers.size());
                Registers.push_back({ Test, false, false, true });
            }
            if (!Registers[S].Boolean)
            {
                return false;
            }
            Code.push_back({ ~(Here() + 1), S, 1, 0 });
            return true;
        }

        bool Body(int Head, std::vector<size_t>& Breaks, uint32_t Level)
        {
            if (Level > 128 || Line() != "{")
            {
                return false;
            }
            Depth = std::max(Depth, Level);
            for (;;)
            {
                auto Statement = Line();
                if (Statement.empty() || Code.size() >= 3072)
                {
                    return false;
                }
                if (Statement == "}")
                {
                    return true;
                }
                if (Statement == "for (;;)")
                {
                    if (!Loop(Level + 1))
                    {
                        return false;
                    }
                }
                else if (Statement == "break;" || Statement == "continue;")
                {
                    if (Statement == "break;")
                    {
                        Breaks.push_back(Code.size());
                    }
                    Code.push_back({ 0, 0, 0, Head });
                }
                else if (Statement.starts_with("if (") &&
                    Statement.ends_with(')'))
                {
                    auto Test = Statement.substr(4, Statement.size() - 5);
                    auto Start = Code.size();
                    auto And = Test.find(" && ");
                    if (!Condition(Test.substr(0, And)) ||
                        (And != Text::npos &&
                            !Condition(Test.substr(And + 4))))
                    {
                        return false;
                    }
                    auto End = Code.size();
                    if (!Body(Head, Breaks, Level + 1))
                    {
                        return false;
                    }
                    bool Other = Line(false) == "else";
                    auto Skip = Code.size();
                    if (Other)
                    {
                        Line();
                        Code.push_back({ 0, 0, 0, 0 });
                    }
                    for (auto I = Start; I < End; ++I)
                    {
                        if (Code[I].Next)
                        {
                            Code[I].D = ~Here();
                        }
                        else
                        {
                            Code[I].Next = Here();
                        }
                    }
                    if (Other)
                    {
                        if (!Body(Head, Breaks, Level + 1))
                        {
                            return false;
                        }
                        Code[Skip].Next = Here();
                    }
                }
                else if (!Assign(Statement))
                {
                    return false;
                }
            }
        }

        bool Loop(uint32_t Level)
        {
            auto Head = Here();
            std::vector<size_t> Exits;
            if (!Body(Head, Exits, Level) || Exits.empty())
            {
                return false;
            }
            Code.push_back({ 0, 0, 0, Head });
            for (auto Index : Exits)
            {
                Code[Index].Next = Here();
            }
            return true;
        }

    public:
        void Lower(std::string& Source)
        {
            auto First = Source.find("for (;;)");
            if (First == Text::npos || Source.size() - First < 4096 ||
                Source.find("YukariFlow") != Text::npos)
            {
                return;
            }
            Prefix = Text(Source).substr(0, First);
            Rest = Text(Source).substr(First);
            if (Line() != "for (;;)" || !Loop(1) || Depth < 24)
            {
                return;
            }
            auto Count = std::to_string(Registers.size());
            std::string Body = "{\nstatic const int4 YukariFlowCode[" +
                std::to_string(Code.size()) + "] = {\n";
            for (auto const& Op : Code)
            {
                Body += "int4(" + std::to_string(Op.D) + ", " +
                    std::to_string(Op.S) + ", " + std::to_string(Op.K) +
                    ", " + std::to_string(Op.Next) + "),\n";
            }
            Body += "};\nint YukariFlowData[" + Count + "] = (int[" + Count +
                "])0;\n";
            std::string Publish;
            for (size_t N = 1; N < Registers.size(); ++N)
            {
                auto const& R = Registers[N];
                if (R.Local)
                {
                    continue;
                }
                auto Slot = "YukariFlowData[" + std::to_string(N) + "]";
                std::string Name(R.Name);
                Body += Slot + " = int(" + Name + ");\n";
                if (R.Written)
                {
                    Publish += Name + " = " + Slot +
                        (R.Boolean ? " != 0;\n" : ";\n");
                }
            }
            Body += "int YukariFlowPC = 1;\n[loop] while (YukariFlowPC != " +
                std::to_string(Here()) + R"()
{
    int4 YukariFlowOp = YukariFlowCode[YukariFlowPC - 1];
    int YukariFlowValue = YukariFlowData[YukariFlowOp.y];
    [branch] if (YukariFlowOp.x < 0)
    {
        YukariFlowPC = YukariFlowValue < YukariFlowOp.z ?
            YukariFlowOp.w : ~YukariFlowOp.x;
    }
    else
    {
        YukariFlowData[YukariFlowOp.x] = YukariFlowValue + YukariFlowOp.z;
        YukariFlowPC = YukariFlowOp.w;
    }
}
)";
            Source.replace(First, Source.size() - First - Rest.size(),
                Body + Publish + "}\n");
            Trace("Scalar control depth=%u states=%zu registers=%zu", Depth,
                Code.size(), Registers.size());
        }
    };
}
