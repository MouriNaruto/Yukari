/*
 * PROJECT:    Yukari
 * FILE:       StageInterface.h
 * PURPOSE:    Preserve Vulkan locations across HLSL stage interfaces
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include <spirv_hlsl.hpp>
#include <algorithm>
#include <string>
#include <vector>

namespace Yukari
{
    // Cross transposes GLSL matrices to HLSL. A column in SPIR-V occupies
    // one location, so the corresponding HLSL row needs one semantic.
    inline void InterfaceMatrices(
        std::string& Source,
        size_t Start)
    {
        auto End = Source.find("};", Start);
        while (End != std::string::npos &&
            (Start = Source.find("float", Start)) < End)
        {
            auto Name = Start + 8;
            if (Name < End && Source[Start - 1] == ' ' &&
                Source[Start + 5] >= '2' && Source[Start + 5] <= '4' &&
                Source[Start + 6] == 'x' && Source[Start + 7] >= '2' &&
                Source[Start + 7] <= '4' && Source[Name] == ' ' &&
                Source.find(" : TEXCOORD", Name) < Source.find(';', Name))
            {
                Source.insert(Start, "row_major ");
                End += 10;
                Name += 10;
            }
            Start = Name;
        }
    }

    // The native signature has one field per semantic. Keep the original
    // globals and explicitly gather/scatter the lanes in Cross's wrapper.
    inline bool PackInterface(
        spirv_cross::CompilerHLSL const& Compiler,
        spirv_cross::SmallVector<spirv_cross::Resource> const& Variables,
        std::string& Source,
        bool Input,
        bool Target)
    {
        auto Header = Source.find(Input ? "struct SPIRV_Cross_Input\n" :
            "struct SPIRV_Cross_Output\n");
        if (Header == std::string::npos)
        {
            return true;
        }
        InterfaceMatrices(Source, Header);
        std::vector<uint32_t> Locations;
        for (auto const& V : Variables)
        {
            if (!Compiler.has_decoration(V.id, spv::DecorationComponent) ||
                !Compiler.get_decoration(V.id, spv::DecorationComponent))
            {
                continue;
            }
            auto L = Compiler.get_decoration(V.id, spv::DecorationLocation);
            if (std::find(Locations.begin(), Locations.end(), L) ==
                Locations.end())
            {
                Locations.push_back(L);
            }
        }
        for (auto Location : Locations)
        {
            std::string Field = "YukariLocation" + std::to_string(Location);
            while (Source.find(Field) != std::string::npos)
            {
                Field += '_';
            }
            auto Tag = std::string(Target ? " : SV_Target" : " : TEXCOORD") +
                std::to_string(Location) + ";";
            std::string Prefix;
            uint32_t Used = 0;
            uint32_t Width = 0;
            size_t First = std::string::npos;
            for (auto const& V : Variables)
            {
                if (!Compiler.has_decoration(V.id, spv::DecorationLocation) ||
                    Compiler.get_decoration(V.id, spv::DecorationLocation) !=
                        Location)
                {
                    continue;
                }
                auto Lane = Compiler.get_decoration(V.id,
                    spv::DecorationComponent);
                auto const& T = Compiler.get_type(V.type_id);
                if (Lane > 3 || !T.vecsize || T.vecsize > 4 - Lane ||
                    T.columns != 1 || !T.array.empty() || T.width != 32 ||
                    Compiler.get_decoration(V.id, spv::DecorationIndex))
                {
                    return false;
                }
                uint32_t Mask = ((1u << T.vecsize) - 1) << Lane;
                if (Mask & Used)
                {
                    return false;
                }
                auto Name = Compiler.get_name(V.id);
                if (Name.empty())
                {
                    Name = Compiler.get_fallback_name(V.id);
                }
                auto Declaration = " " + Name + Tag;
                auto At = Source.find(Declaration, Header);
                if (At >= Source.find("};", Header))
                {
                    return false;
                }
                auto Line = Source.rfind('\n', At) + 1;
                auto Base = Source.substr(Line, At - Line);
                if (T.vecsize > 1)
                {
                    if (Base.empty() || Base.back() !=
                        static_cast<char>('0' + T.vecsize))
                    {
                        return false;
                    }
                    Base.pop_back();
                }
                if (Used && Prefix != Base)
                {
                    return false;
                }
                Prefix = Base;
                Used |= Mask;
                Width = std::max(Width, Lane + T.vecsize);
                First = std::min(First, Line);
                Source.erase(Line, At + Declaration.size() + 1 - Line);
                auto Swizzle = std::string("xyzw" + Lane, T.vecsize);
                auto Old = Input ? " = stage_input." + Name + ";" :
                    "stage_output." + Name + " = ";
                auto Use = Source.find(Old, Header);
                if (Use == std::string::npos)
                {
                    return false;
                }
                Source.replace(Use, Old.size(), Input ?
                    " = " + Field + "." + Swizzle + ";" :
                    "stage_output." + Field + "." + Swizzle + " = ");
            }
            if (!Used || First == std::string::npos)
            {
                return false;
            }
            auto Declaration = Prefix + std::to_string(Width) + " " + Field;
            Source.insert(First, Declaration + Tag + "\n");
            if (Input)
            {
                auto Entry = Source.find(" main(SPIRV_Cross_Input stage_input");
                auto Brace = Source.find('{', Entry);
                if (Brace == std::string::npos)
                {
                    return false;
                }
                auto Scalar = Prefix.substr(Prefix.rfind(' ') + 1);
                Source.insert(Brace + 1, "\n    " + Scalar +
                    std::to_string(Width) + " " + Field + " = stage_input." +
                    Field + ";");
            }
            else if (Used != (1u << Width) - 1)
            {
                auto Var = Source.find("SPIRV_Cross_Output stage_output;");
                auto End = Source.find(';', Var);
                if (End == std::string::npos)
                {
                    return false;
                }
                Source.insert(End + 1, "\n    stage_output." + Field + " = 0;");
            }
            Trace("SM4 signature location=%u input=%u lanes=0x%X",
                Location, Input ? 1u : 0u, Used);
        }
        return true;
    }
}
