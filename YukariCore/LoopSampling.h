/*
 * PROJECT:    Yukari
 * FILE:       LoopSampling.h
 * PURPOSE:    Preserve texture footprints in fragment loops
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "LoopRanges.h"
#include <string>

namespace Yukari::FragmentLoops
{
    // A read from immutable input at a fixed coordinate can be hoisted.
    // A uniform translation changes the position but not the footprint;
    // in that case keep the sample inside the loop and hoist only slopes.
    inline std::string GradientBase(std::string const& Source, Text Body,
        Text Coord, Text Before)
    {
        Text Value = Coord;
        if (Value.starts_with('('))
        {
            Value.remove_prefix(1);
        }
        auto First = Value.find_first_not_of(Identifier);
        auto Field = Value.substr(0, First);
        if (!Token(Field))
        {
            return {};
        }
        std::string Name(Field);
        bool Vector = Source.find("static float2 " + Name + ";") != Text::npos;
        if (Source.find("    " + Name + " = YukariLocation") == Text::npos ||
            (!Vector && (!Value.starts_with(Name + ".xy") ||
                Source.find("static float4 " + Name + ";") == Text::npos)))
        {
            return {};
        }
        if (!Vector)
        {
            Name += ".xy";
        }
        auto Tail = Value.substr(Name.size());
        if (Contains(Before, Field) || Contains(Body.substr(
            Value.data() - Body.data() + Field.size()), Field))
        {
            return {};
        }
        if (Tail.ends_with(".xx"))
        {
            Tail.remove_suffix(3);
        }
        if (Tail.empty() || (Tail.starts_with(" * ") &&
            Tail.find_first_not_of(" 0123456789.f+-*()") == Text::npos))
        {
            return std::string(Coord);
        }
        constexpr Text Shift = " + (float(";
        auto End = Tail.find(") * ", Shift.size());
        if (!Vector || !Tail.starts_with(Shift) || End == Text::npos ||
            !Tail.ends_with(')') || Tail.find_first_not_of(
                "0123456789.f-", End + 4) != Tail.size() - 1)
        {
            return {};
        }
        std::string Id(Tail.substr(Shift.size(), End - Shift.size()));
        auto Loop = Before.rfind("while (" + Id + " < ");
        if (Loop == Text::npos || Before.find("int " + Id + " = 0;") >= Loop ||
            Before.find("if (") != Text::npos)
        {
            return {};
        }
        auto From = Loop + 7 + Id.size() + 3;
        auto Bound = Before.substr(From, Before.find(')', From) - From);
        auto Uniform = Bound.substr(0, Bound.find('.'));
        if (!Token(Uniform) || Source.find(" " + std::string(Uniform) +
            " : packoffset(") == Text::npos || !Token(Id) ||
            Body.find(Id + "++;") == Text::npos)
        {
            return {};
        }
        return Name;
    }

    inline void Gradients(std::string& Source)
    {
        auto Main = Source.find("void frag_main()\n{\n");
        if (Main == Text::npos || Source.find(".Sample(") == Text::npos ||
            Source.find("YukariSlopeX") != Text::npos ||
            Source.find("YukariLoopTexel") != Text::npos)
        {
            return;
        }
        Main = Source.find('{', Main) + 1;
        auto Loop = std::min(Source.find("while (", Main),
            Source.find("for (", Main));
        auto End = Source.find("\n}", Main);
        if (Loop >= End)
        {
            return;
        }
        auto At = Source.find(".Sample(", Loop);
        if (At >= End || Source.find(".Sample(", At + 1) < End)
        {
            return;
        }
        auto Start = Source.find_last_not_of(Identifier, At - 1) + 1;
        auto Texture = Source.substr(Start, At - Start);
        auto Declaration = "Texture2D<float4> " + Texture + " : register(t";
        if (Source.find(Declaration) > Main)
        {
            return;
        }
        auto First = Source.find(", ", At);
        uint32_t Depth = 0;
        auto Last = First;
        for (; Last < End; ++Last)
        {
            if (Source[Last] == '(')
            {
                ++Depth;
            }
            else if (Source[Last] == ')')
            {
                if (!Depth)
                {
                    break;
                }
                --Depth;
            }
        }
        if (Last >= End || First + 2 >= Last)
        {
            return;
        }
        Text Code(Source);
        auto Coord = Code.substr(First + 2, Last - First - 2);
        bool Literal = Coord.ends_with(".xx") && Coord.find_first_not_of(
            "0123456789.f-") == Coord.size() - 2;
        std::string Prelude;
        if (!Literal)
        {
            auto Base = GradientBase(Source, Code.substr(Main, End - Main),
                Coord, Code.substr(Main, At - Main));
            if (Base.empty())
            {
                return;
            }
            if (Base == Coord && Source.find("discard;", Last) < End)
            {
                auto Call = Source.substr(Start, Last - Start + 1);
                auto Sampler = Source.substr(At + 8, First - At - 8);
                if (Token(Sampler))
                {
                    Source.replace(Start, Call.size(), "YukariLoopTexel");
                    Source.insert(Main, "\n    float4 YukariLoopTexel = " +
                        Call + ";");
                    Trace("Fragment invariant sample before discard loop");
                    return;
                }
            }
            Prelude = "\n    float2 YukariSlopeX = ddx(" + Base +
                ");\n    float2 YukariSlopeY = ddy(" + Base + ");";
        }
        Source.insert(Last, Literal ? ", 0.0f.xx, 0.0f.xx" :
            ", YukariSlopeX, YukariSlopeY");
        Source.insert(At + 7, "Grad");
        auto Hint = Source.rfind("[unroll]", Loop);
        if (Hint != Text::npos && Hint > Main &&
            Source.find_first_not_of(" \n", Hint + 8) == Loop)
        {
            Source.erase(Hint, 8);
        }
        Source.insert(Main, Prelude);
        Trace("Fragment loop gradients literal=%u", Literal ? 1u : 0u);
    }
}
