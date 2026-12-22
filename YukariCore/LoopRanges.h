/*
 * PROJECT:    Yukari
 * FILE:       LoopRanges.h
 * PURPOSE:    Preserve finite induction domains in structured HLSL
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include <charconv>
#include <string_view>

namespace Yukari::FragmentLoops
{
    using Text = std::string_view;
    constexpr char Identifier[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
        "abcdefghijklmnopqrstuvwxyz0123456789_";

    inline bool Token(Text Value)
    {
        return !Value.empty() && Value.find_first_not_of(Identifier) ==
            Text::npos;
    }

    inline bool Contains(Text Source, Text Name)
    {
        for (size_t At = 0; (At = Source.find(Name, At)) != Text::npos;)
        {
            auto End = At + Name.size();
            if ((!At || Source.find_first_not_of(Identifier, At - 1) == At - 1)
                && (End == Source.size() ||
                    Source.find_first_not_of(Identifier, End) == End))
            {
                return true;
            }
            At = End;
        }
        return false;
    }

    inline bool SmallCount(Text Value)
    {
        uint32_t Count = 0;
        auto End = Value.data() + Value.size();
        auto Result = std::from_chars(Value.data(), End, Count);
        return Result.ec == std::errc() && Result.ptr == End &&
            Count > 1 && Count <= 64;
    }

    inline bool UniformElement(Text Code, Text Value)
    {
        auto Open = Value.find('[');
        if (Open == Text::npos || !Token(Value.substr(0, Open)) ||
            !Value.ends_with(']') || Value.size() <= Open + 2 ||
            Value.find_first_not_of("0123456789", Open + 1) != Value.size() - 1)
        {
            return false;
        }
        auto Name = std::string(Value.substr(0, Open));
        auto At = Code.find("\n    int " + Name + "[");
        return At != Text::npos && Code.find("] : packoffset(", At) <
            Code.find(';', At);
    }

    inline bool UniformRange(
        Text Code,
        Text Header,
        std::string& Counter,
        std::string& Start,
        std::string& Limit)
    {
        if (!Header.starts_with("for (int "))
        {
            return false;
        }
        auto From = Header.find(" = ", 9);
        auto To = Header.find(';', From);
        if (To == Text::npos || !Token(Header.substr(9, From - 9)))
        {
            return false;
        }
        Counter = Header.substr(9, From - 9);
        auto Middle = "; " + Counter + " < ";
        auto Tail = "; " + Counter + "++)";
        if (!Header.substr(To).starts_with(Middle) ||
            !Header.ends_with(Tail) ||
            Header.size() <= To + Middle.size() + Tail.size())
        {
            return false;
        }
        Start = Header.substr(From + 3, To - From - 3);
        Limit = Header.substr(To + Middle.size(),
            Header.size() - To - Middle.size() - Tail.size());
        return UniformElement(Code, Start) && UniformElement(Code, Limit);
    }

    // Only a local counter initialized to zero with a unit increment.
    inline bool Range(Text Header, std::string& Counter, std::string& Limit)
    {
        if (!Header.starts_with("for (int "))
        {
            return false;
        }
        auto Space = Header.find(' ', 9);
        if (Space == Text::npos || Space == 9)
        {
            return false;
        }
        Counter = Header.substr(9, Space - 9);
        auto Begin = "for (int " + Counter + " = 0; " + Counter + " < ";
        auto End = "; " + Counter + "++)";
        if (!Header.starts_with(Begin) || !Header.ends_with(End) ||
            Header.size() <= Begin.size() + End.size())
        {
            return false;
        }
        Limit = Header.substr(Begin.size(), Header.size() - Begin.size() -
            End.size());
        return Token(Limit);
    }

    // An invariant conditional return is either taken on entry or never
    // taken. This avoids FXC trying to unroll the enclosing unbounded loop
    // after its own zero-trip warning for the countdown.
    inline std::string InvariantReturn(Text Header, Text Body)
    {
        if (!Header.starts_with("for (int "))
        {
            return {};
        }
        auto From = Header.find(" = ", 9);
        auto End = Header.find(';', From);
        if (End == Text::npos || From == 9)
        {
            return {};
        }
        std::string Index(Header.substr(9, From - 9));
        auto Start = Header.substr(From + 3, End - From - 3);
        if (!Token(Start) || Header.substr(End) !=
            "; " + Index + " > 0; " + Index + "--)" || Contains(Body, Index))
        {
            return {};
        }
        auto First = Body.find_first_not_of(" \n");
        if (First == Text::npos || Body.substr(First, 4) != "if (" ||
            Body.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
                "0123456789_ .<>()[]{};\n") != Text::npos)
        {
            return {};
        }
        auto Test = Body.find(')', First);
        auto Brace = Body.find('{', Test);
        auto Return = Body.find_first_not_of(" \n", Brace + 1);
        auto Stop = Body.find(';', Return);
        if (Brace == Text::npos || Stop == Text::npos ||
            Body.find('(', First + 4) != Text::npos ||
            Body.find_first_not_of(" \n", Test + 1) != Brace ||
            !Body.substr(Return).starts_with("return ") ||
            Body.find_first_not_of(" \n}", Stop + 1) != Text::npos)
        {
            return {};
        }
        return "if (" + std::string(Start) + " > 0)";
    }
}
