/*
 * PROJECT:    Yukari
 * FILE:       LiteralStores.h
 * PURPOSE:    Compact straight-line constant writes to raw buffers
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "YukariCore.h"
#include <algorithm>
#include <iterator>
#include <string>
#include <string_view>

namespace Yukari
{
    // Only accept the literal constructors, component selections and bit
    // casts produced by Cross. Never move a read or a call into static data.
    inline bool IsStoreLiteral(std::string_view Value)
    {
        constexpr std::string_view Constructors[] = {
            "asuint", "asint", "asfloat", "uint", "uint2", "uint3", "uint4",
            "int", "int2", "int3", "int4", "float", "float2", "float3",
            "float4", "float2x2", "float2x3", "float2x4", "float3x2",
            "float3x3", "float3x4", "float4x2", "float4x3", "float4x4" };
        constexpr char Separators[] = " (),-+[].";
        size_t At = 0;
        while ((At = Value.find_first_not_of(Separators, At)) != Value.npos)
        {
            auto End = Value.find_first_of(Separators, At);
            auto Token = Value.substr(At, End - At);
            bool Number = Token.front() >= '0' && Token.front() <= '9' &&
                Token.find_first_not_of("0123456789eEfFuU") == Token.npos;
            bool Swizzle = At && Value[At - 1] == '.' &&
                Token.find_first_not_of("xyzw") == Token.npos;
            if (!Number && !Swizzle && Token != "true" && Token != "false")
            {
                if (End == Value.npos || Value[End] != '(' ||
                    std::find(std::begin(Constructors), std::end(Constructors),
                        Token) == std::end(Constructors))
                {
                    return false;
                }
            }
            At = End;
        }
        return true;
    }

    // Keep one GPU store of the original width per iteration, in program
    // order. In particular, strided matrix columns are not packed together.
    // This avoids inlining the entire GS scatter path at every literal store.
    inline void FoldStoreRuns(
        std::string& Source,
        std::string const& Name,
        uint32_t& Remaining)
    {
        auto Prefix = "\n    " + Name + ".Store";
        size_t Start = 0;
        while (Remaining >= 8 && (Start = Source.find(Prefix, Start)) !=
            std::string::npos)
        {
            size_t End = Start;
            uint32_t Count = 0;
            uint32_t Widths = 0;
            std::string Locations;
            std::string Values;
            while (Count < Remaining && Count < 512 &&
                !Source.compare(End, Prefix.size(), Prefix))
            {
                size_t At = End + Prefix.size();
                uint32_t Width = 1;
                if (Source[At] >= '2' && Source[At] <= '4')
                {
                    Width = Source[At++] - '0';
                }
                if (Source[At++] != '(')
                {
                    break;
                }
                auto Comma = Source.find_first_not_of("0123456789", At);
                if (Comma <= At || Comma - At > 9 ||
                    Source.compare(Comma, 2, ", "))
                {
                    break;
                }
                auto Close = Source.find_first_of(";\n", Comma);
                if (Close == std::string::npos || Close <= Comma + 3 ||
                    Source.compare(Close - 1, 2, ");"))
                {
                    break;
                }
                auto Value = Source.substr(Comma + 2, Close - Comma - 3);
                if (!IsStoreLiteral(Value))
                {
                    break;
                }
                if (Count)
                {
                    Locations += ",\n";
                    Values += ",\n";
                }
                Locations += "uint2(" + Source.substr(At, Comma - At) + "u, " +
                    std::to_string(Width) + "u)";
                Values += "uint4(" + Value;
                for (uint32_t N = Width; N < 4; ++N)
                {
                    Values += ", 0u";
                }
                Values += ")";
                Widths |= 1u << Width;
                ++Count;
                End = Close + 1;
            }
            if (Count < 8)
            {
                Start = Count ? End : Start + Prefix.size();
                continue;
            }
            auto Length = std::to_string(Count);
            std::string Code = "\n    {\n        static const uint2 "
                "YukariLocations[" + Length + "] = {\n" + Locations +
                " };\n        static const uint4 YukariValues[" + Length +
                "] = {\n" + Values + " };\n        [loop] for (uint "
                "YukariRow = 0u; YukariRow < " + Length +
                "u; ++YukariRow)\n        {\n";
            for (uint32_t N = 1; N <= 4; ++N)
            {
                if (!(Widths & (1u << N)))
                {
                    continue;
                }
                Code += "            ";
                if (Widths != (1u << N))
                {
                    Code += "if (YukariLocations[YukariRow].y == " +
                        std::to_string(N) + "u) ";
                }
                Code += Name + ".Store" + (N == 1 ? "" : std::to_string(N)) +
                    "(YukariLocations[YukariRow].x, YukariValues[YukariRow]." +
                    std::string("xyzw", N) + ");\n";
            }
            Code += "        }\n    }";
            Source.replace(Start, End - Start, Code);
            Start += Code.size();
            Remaining -= Count;
            Trace("Literal store loop binding=%s stores=%u", Name.c_str(),
                Count);
        }
    }
}
