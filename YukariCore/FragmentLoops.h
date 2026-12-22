/*
 * PROJECT:    Yukari
 * FILE:       FragmentLoops.h
 * PURPOSE:    Preserve structured fragment control flow for FXC
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "YukariCore.h"
#include "LoopRanges.h"
#include "ScalarRegion.h"
#include <algorithm>
#include <string_view>

namespace Yukari
{
    namespace FragmentLoops
    {
        struct Block
        {
            size_t Header = 0;
            size_t Body = 0;
            std::string_view Statement;
            bool Loop = false;
            bool Switch = false;
            bool Break = false;
            bool Continue = false;
            std::string Flag;
            std::string Next;
        };

        struct Edit
        {
            size_t At;
            size_t Length;
            std::string Text;
        };

        // An unused induction variable cannot escape or be mutated by the
        // body. Preserve Cross's simultaneous Phi updates in their original
        // order after the body, outside its lexical scope.
        inline bool SingleTrip(
            std::string_view Header,
            std::string_view Body,
            std::string& Updates)
        {
            if (Header.substr(0, 9) != "for (int " || Header.back() != ')')
            {
                return false;
            }
            Header.remove_prefix(9);
            auto At = Header.find_first_not_of(Identifier);
            if (!At || At == std::string_view::npos)
            {
                return false;
            }
            std::string Index(Header.substr(0, At));
            auto Pattern = Index + " = 0; " + Index + " < 1; " + Index + "++";
            if (Header.substr(0, Pattern.size()) != Pattern)
            {
                return false;
            }
            for (auto P = Body.find(Index); P != std::string_view::npos;
                P = Body.find(Index, P + Index.size()))
            {
                auto End = P + Index.size();
                if ((!P || Body.find_first_not_of(Identifier, P - 1) == P - 1)
                    && (End == Body.size() ||
                        Body.find_first_not_of(Identifier, End) == End))
                {
                    return false;
                }
            }
            Header.remove_prefix(Pattern.size());
            Header.remove_suffix(1);
            while (!Header.empty())
            {
                if (Header.substr(0, 2) != ", ")
                {
                    return false;
                }
                Header.remove_prefix(2);
                auto End = Header.find(',');
                auto Copy = Header.substr(0, End);
                auto Left = Copy.find_first_not_of(Identifier);
                if (!Left || Left == std::string_view::npos ||
                    Copy.substr(Left, 3) != " = " || Left + 3 >= Copy.size() ||
                    Copy.find_first_not_of(Identifier, Left + 3) !=
                        std::string_view::npos ||
                    Copy.substr(0, Left) == Index ||
                    Copy.substr(Left + 3) == Index)
                {
                    return false;
                }
                Updates += " " + std::string(Copy) + ";";
                Header.remove_prefix(Copy.size());
            }
            return true;
        }

        // A continue through a switch is illegal in HLSL (X3708). Break
        // out of each intervening switch, then continue the enclosing loop.
        inline std::string ContinueToLoop(std::vector<Block>& Stack)
        {
            auto Top = Stack.size();
            while (Top && !Stack[Top - 1].Loop)
            {
                --Top;
            }
            if (!Top)
            {
                return {};
            }
            Stack[Top - 1].Continue = true;
            std::string Next = "continue;";
            for (size_t N = Top; N < Stack.size(); ++N)
            {
                auto& Item = Stack[N];
                if (Item.Switch)
                {
                    Item.Flag = "YukariContinue" + std::to_string(Item.Header);
                    Item.Next = Next;
                    Next = "{ " + Item.Flag + " = true; break; }";
                }
            }
            return Next;
        }

        inline void Lower(std::string& Source, bool* ViewTable)
        {
            if (Source.find("for (") == std::string::npos &&
                Source.find("while (") == std::string::npos &&
                Source.find("} while") == std::string::npos &&
                (Source.find("switch (") == std::string::npos ||
                    Source.find("continue;") == std::string::npos))
            {
                return;
            }
            if (Source.find("YukariContinue") != std::string::npos)
            {
                return;
            }
            std::string_view Code(Source);
            std::vector<Edit> Edits;
            std::vector<Block> Stack;
            std::string_view Previous;
            size_t Header = 0;
            for (size_t Start = 0; Start < Code.size();)
            {
                auto End = Code.find('\n', Start);
                if (End == std::string_view::npos)
                {
                    End = Code.size();
                }
                auto At = Code.find_first_not_of(" \t", Start);
                Start = End + 1;
                if (At >= End)
                {
                    continue;
                }
                auto Line = Code.substr(At, End - At);
                if (Line == "{")
                {
                    Block Item;
                    Item.Header = Header;
                    Item.Body = At + 1;
                    Item.Statement = Previous;
                    auto Head = Previous;
                    while (!Head.empty() && Head.front() == '[')
                    {
                        auto Last = Head.find(']');
                        if (Last == std::string_view::npos)
                        {
                            return;
                        }
                        Head.remove_prefix(Last + 1);
                        while (!Head.empty() && Head.front() == ' ')
                        {
                            Head.remove_prefix(1);
                        }
                    }
                    Item.Loop = Head.substr(0, 5) == "for (" ||
                        Head.substr(0, 7) == "while (" || Head == "do";
                    Item.Switch = Head.substr(0, 8) == "switch (";
                    Stack.push_back(std::move(Item));
                }
                else if (Line == "break;")
                {
                    for (auto I = Stack.rbegin(); I != Stack.rend(); ++I)
                    {
                        if (I->Switch || I->Loop)
                        {
                            I->Break = true;
                            break;
                        }
                    }
                }
                else if (Line == "continue;")
                {
                    auto Jump = ContinueToLoop(Stack);
                    if (Jump.empty())
                    {
                        return;
                    }
                    if (Jump != Line)
                    {
                        Edits.push_back({ At, Line.size(), Jump });
                    }
                }
                else if (Line.front() == '}')
                {
                    if (Stack.empty())
                    {
                        return;
                    }
                    auto Item = Stack.back();
                    Stack.pop_back();
                    auto Head = Item.Statement;
                    bool Once = Head == "do" && (Line == "} while(false);" ||
                        Line == "} while (false);");
                    if (!Item.Flag.empty())
                    {
                        Edits.push_back({ Item.Header, 0,
                            "bool " + Item.Flag + " = false; " });
                        Edits.push_back({ At + 1, 0, " if (" + Item.Flag +
                            ") " + Item.Next });
                    }
                    else if (!Item.Continue && (Once || (Head == "for (;;)" &&
                        Previous == "break;" && Line == "}")))
                    {
                        // A single-exit wrapper has no back edge. Forcing
                        // unrolling here can expand every inner loop too.
                        // FXC can omit a switch containing only default.
                        // Keep an explicit matching case even for a literal.
                        Edits.push_back({ Item.Header, Head.size(),
                            Item.Break ? "switch (0) { case 0:" : "" });
                        auto Close = !Item.Break ? "}" : Previous == "break;" ?
                            "} }" : "} break; }";
                        Edits.push_back({ At, Line.size(), Close });
                    }
                    else if (ViewTable && Item.Loop && !Item.Break &&
                        (Head == "for (;;)" || Head == "do" ||
                            Head.substr(0, 7) == "while ("))
                    {
                        // FXC rejects even conditionally unreachable cycles
                        // with no visible exit. Predicate these loops on a
                        // nonempty raster domain. Valid framebuffers always
                        // have both dimensions, so this never limits a live
                        // invocation's iterations or changes its back edge.
                        *ViewTable = true;
                        Edits.push_back({ Item.Body, 0,
                            " if (any(YukariPointStates[64].xy == 0u))"
                            " { discard; break; }" });
                        if (Head == "while (true)" && Stack.size() == 1 &&
                            Code.substr(End, 2) == "\n}")
                        {
                            auto Signature = Stack.front().Statement;
                            auto Type = Signature.substr(0,
                                Signature.find(' '));
                            if (Type != "void" && !Type.empty())
                            {
                                Edits.push_back({ At + 1, 0,
                                    " return (" + std::string(Type) + ")0;" });
                            }
                        }
                    }
                    else if (Item.Loop && !Item.Break && !Item.Continue &&
                        Line == "}")
                    {
                        auto From = Item.Header + Head.size();
                        auto Body = Code.substr(Item.Body, At - Item.Body);
                        std::string Updates, Counter, Limit;
                        auto Return = InvariantReturn(Head, Body);
                        if (!Return.empty())
                        {
                            Edits.push_back({ Item.Header, Head.size(),
                                Return });
                        }
                        else if (SingleTrip(Head, Code.substr(From, At - From),
                            Updates))
                        {
                            Edits.push_back({ Item.Header, Head.size(), "" });
                            Edits.push_back({ At + 1, 0, Updates });
                        }
                        else if (Range(Head, Counter, Limit) &&
                            !Contains(Body, Limit) && !Contains(Body, Counter))
                        {
                            // For j < N and k < j the outer bound is a
                            // conservative unroll domain. Retain k < j as
                            // the real exit. Neither index escapes the body.
                            for (auto P = Stack.rbegin(); P != Stack.rend();
                                ++P)
                            {
                                std::string Outer, Bound;
                                if (!P->Loop || !Range(P->Statement, Outer,
                                    Bound) || Outer != Limit)
                                {
                                    continue;
                                }
                                if (SmallCount(Bound) && !Contains(Code.substr(
                                    P->Body, Item.Header - P->Body), Outer))
                                {
                                    auto Loop = "[unroll] for (int " + Counter +
                                        " = 0; " + Counter + " < " + Bound +
                                        "; " + Counter + "++)";
                                    Edits.push_back({ Item.Header, Head.size(),
                                        Loop });
                                    Edits.push_back({ Item.Body, 0, " if (" +
                                        Counter + " >= " + Limit +
                                        ") break;" });
                                }
                                break;
                            }
                        }
                    }
                }
                Header = At;
                Previous = Line;
            }
            if (!Stack.empty() || Edits.empty())
            {
                return;
            }
            std::sort(Edits.begin(), Edits.end(),
                [](Edit const& A, Edit const& B) { return A.At > B.At; });
            for (auto const& Change : Edits)
            {
                Source.replace(Change.At, Change.Length, Change.Text);
            }
            Trace("SM4 structured fragment edits=%zu", Edits.size());
        }
    }
}
