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
#include <map>
#include <string>

namespace Yukari
{
    // Cross transposes GLSL matrices to HLSL. A column in SPIR-V occupies
    // one location, so the corresponding HLSL row needs one semantic.
    inline void InterfaceMatrices(std::string& Source, size_t Start)
    {
        auto End = Source.find("};", Start);
        while (End != std::string::npos &&
            (Start = Source.find("float", Start)) < End)
        {
            auto Name = Start + 8;
            if (Name < End && Source[Start - 1] == ' ' &&
                Source[Start + 5] >= '2' && Source[Start + 5] <= '4' &&
                Source[Start + 6] == 'x' && Source[Start + 7] >= '2' &&
                Source[Name] == ' ' &&
                Source.find(" : TEXCOORD", Name) < Source.find(';', Name))
            {
                Source.insert(Start, "row_major ");
                End += 10;
                Name += 10;
            }
            Start = Name;
        }
    }

    // Keep the globals used by the shader. Replace only the signature and
    // the copies in the entry wrapper. A member array advances locations,
    // not components; its neighbours can be arrays of different lengths.
    struct InterfaceSlots
    {
        using Type = spirv_cross::SPIRType;
        struct Slot
        {
            std::string Prefix;
            std::string Scalar;
            std::string Copies;
            uint32_t Used = 0;
            uint32_t Width = 0;
        };

        SampleCompiler& Compiler;
        bool Input;
        std::string Name;
        std::map<uint32_t, Slot> Slots;

        bool Add(Type const& T, uint32_t& Location, uint32_t Lane,
            std::string const& Path, std::string const& Prefix,
            size_t Dimensions)
        {
            if (Location >= 64)
            {
                return false;
            }
            if (Dimensions)
            {
                auto N = Dimensions - 1;
                // A nonliteral dimension holds a SPIR-V ID, not the
                // length. Resolve it after applying this stage's map.
                auto Count = T.array_size_literal[N] ? T.array[N] :
                    this->Compiler.evaluate_constant_u32(T.array[N]);
                if (!Count || Count > 64 - Location)
                {
                    return false;
                }
                for (uint32_t I = 0; I < Count; ++I)
                {
                    if (!Add(T, Location, Lane,
                        Path + "[" + std::to_string(I) + "]", Prefix, N))
                    {
                        return false;
                    }
                }
                return true;
            }
            if (T.basetype == Type::Struct)
            {
                for (uint32_t I = 0; I < T.member_types.size(); ++I)
                {
                    auto const& M = Compiler.get_type(T.member_types[I]);
                    if (!Add(M, Location, Lane,
                        Path + "." + Compiler.MemberName(T, I), Prefix,
                        M.array.size()))
                    {
                        return false;
                    }
                }
                return true;
            }
            if (Lane > 3 || !T.vecsize || T.vecsize > 4 - Lane ||
                T.width != 32 || !T.columns || T.columns > 64 - Location ||
                (T.basetype != Type::Int && T.basetype != Type::UInt &&
                    T.basetype != Type::Float))
            {
                return false;
            }
            auto Scalar = T.basetype == Type::Float ? "float" :
                T.basetype == Type::Int ? "int" : "uint";
            uint32_t Mask = ((1u << T.vecsize) - 1) << Lane;
            for (uint32_t I = 0; I < T.columns; ++I, ++Location)
            {
                auto& S = Slots[Location];
                if ((S.Used & Mask) || (S.Used &&
                    (S.Prefix != Prefix || S.Scalar != Scalar)))
                {
                    return false;
                }
                S.Scalar = Scalar;
                S.Prefix = Prefix;
                S.Used |= Mask;
                S.Width = std::max(S.Width, Lane + T.vecsize);
                auto Value = T.columns == 1 ? Path :
                    Path + "[" + std::to_string(I) + "]";
                auto Field = Name + std::to_string(Location) + "." +
                    std::string("xyzw" + Lane, T.vecsize);
                S.Copies += Input ? "    " + Value + " = " + Field + ";\n" :
                    "    stage_output." + Field + " = " + Value + ";\n";
            }
            return true;
        }
    };

    // Vulkan leaves an unwritten Position undefined. A D3D rasterizer
    // still needs SV_Position, even when no user varyings survive linking.
    // Supply a clipped position without suppressing vertex execution.
    inline bool RasterPosition(std::string& Source)
    {
        if (Source.find(" : SV_Position;") != std::string::npos)
        {
            return true;
        }
        auto Entry = Source.rfind(" main(");
        auto End = Source.find(')', Entry);
        auto Close = Source.rfind("\n}");
        if (Entry < 4 || End >= Close || Close == std::string::npos)
        {
            return false;
        }
        if (!Source.compare(Entry - 4, 4, "void"))
        {
            Source.insert(Close, "\n    return float4(2, 2, 0, 1);");
            Source.insert(End + 1, " : SV_Position");
            Source.replace(Entry - 4, 4, "float4");
        }
        else
        {
            auto Struct = Source.find("struct SPIRV_Cross_Output\n");
            auto Field = Source.find("};", Struct);
            auto Result = Source.rfind("return stage_output;");
            if (Field >= Entry || Result <= End || Result >= Close)
            {
                return false;
            }
            Source.insert(Result, "stage_output.YukariClip = "
                "float4(2, 2, 0, 1);\n    ");
            Source.insert(Field, "    float4 YukariClip : SV_Position;\n");
        }
        Trace("Undefined vertex position clipped");
        return true;
    }

    // Above the user locations exposed by all three profiles. The number
    // of physical registers, not this semantic index, limits the signature.
    constexpr uint32_t PointLocation = 63;

    inline bool PackInterface(SampleCompiler& Compiler,
        spirv_cross::SmallVector<spirv_cross::Resource> const& Variables,
        std::string& Source, bool Input, bool Target, uint64_t* Link,
        bool Point = false)
    {
        if (Link && Input)
        {
            *Link = 0;
        }
        auto Header = Source.find(Input ? "struct SPIRV_Cross_Input\n" :
            "struct SPIRV_Cross_Output\n");
        if (Header == std::string::npos || (Variables.empty() && !Point))
        {
            return !Point;
        }
        if (!Link && std::none_of(Variables.begin(), Variables.end(),
            [&](auto const& V)
            {
                return Compiler.get_decoration(V.id, spv::DecorationComponent);
            }))
        {
            InterfaceMatrices(Source, Header);
            return true;
        }
        std::string Name = "YukariLocation";
        while (Source.find(Name) != std::string::npos)
        {
            Name += '_';
        }
        InterfaceSlots Layout{ Compiler, Input, Name, {} };
        std::string Tag = Target ? " : SV_Target" : " : TEXCOORD";
        size_t First = std::string::npos;
        for (auto const& V : Variables)
        {
            auto const& T = Compiler.get_type(V.type_id);
            bool Block = Compiler.has_decoration(T.self, spv::DecorationBlock);
            if (Compiler.get_decoration(V.id, spv::DecorationIndex))
            {
                return false;
            }
            auto Count = Block ? T.member_types.size() : 1;
            for (uint32_t I = 0; I < Count; ++I)
            {
                auto const& M = Block ?
                    Compiler.get_type(T.member_types[I]) : T;
                auto Location = Block ? Compiler.MemberLocation(V.id, I) :
                    Compiler.get_decoration(V.id, spv::DecorationLocation);
                auto Lane = Block ? Compiler.get_member_decoration(T.self, I,
                    spv::DecorationComponent) : Compiler.get_decoration(V.id,
                        spv::DecorationComponent);
                auto Field = Block ? Compiler.InterfaceName(T.self) + "_" +
                    Compiler.MemberName(T, I) : Compiler.InterfaceName(V.id);
                auto Ending = Tag + std::to_string(Location) + ";";
                auto At = Source.find(" " + Field +
                    (M.array.empty() ? Ending : "["), Header);
                if (At >= Source.find("};", Header))
                {
                    return false;
                }
                auto Line = Source.rfind('\n', At) + 1;
                auto End = Source.find('\n', At);
                auto Type = Source.rfind(' ', At - 1) + 1;
                if (Source.find(Ending, At) >= End || Type < Line)
                {
                    return false;
                }
                auto Prefix = Source.substr(Line, Type - Line);
                First = std::min(First, Line);
                Source.erase(Line, End + 1 - Line);
                auto Copy = Input ? " = stage_input." + Field + ";" :
                    "stage_output." + Field + " = ";
                auto Use = Source.find(Copy, Header);
                if (Use == std::string::npos)
                {
                    return false;
                }
                auto Start = Source.rfind('\n', Use) + 1;
                auto Value = Input ? Source.rfind(' ', Use - 1) + 1 :
                    Use + Copy.size();
                auto Stop = Input ? Use : Source.find(';', Value);
                if (Value < Start || Stop <= Value ||
                    Stop == std::string::npos ||
                    !Layout.Add(M, Location, Lane,
                        Source.substr(Value, Stop - Value), Prefix,
                        M.array.size()))
                {
                    return false;
                }
                Source.erase(Start, Source.find('\n', Use) + 1 - Start);
            }
        }
        std::string Declarations;
        std::string Copies;
        std::string Position;
        if (Point && !Input)
        {
            if (First == std::string::npos)
            {
                auto Brace = Source.find("{\n", Header);
                if (Brace == std::string::npos)
                {
                    return false;
                }
                First = Brace + 2;
            }
            auto& Center = Layout.Slots[PointLocation];
            Center.Prefix = "    nointerpolation ";
            Center.Scalar = "float";
            Center.Used = 15;
            Center.Copies = "    stage_output." + Name +
                std::to_string(PointLocation) + " = gl_Position;\n";
        }
        else if (Point)
        {
            auto End = Source.find("};", Header);
            if (End == std::string::npos)
            {
                return false;
            }
            auto At = Source.find(" : SV_Position;", Header);
            if (At < End)
            {
                auto Start = Source.rfind(' ', At - 1) + 1;
                Position = Source.substr(Start, At - Start);
            }
            else
            {
                Position = Name + "Position";
                Source.insert(End, "    float4 " + Position +
                    " : SV_Position;\n");
            }
        }
        for (auto const& [Location, S] : Layout.Slots)
        {
            auto Bit = uint64_t(1) << Location;
            if (Link && Input)
            {
                *Link |= Bit;
            }
            if (Link && !(*Link & Bit))
            {
                continue;
            }
            // Prevent FXC packing adjacent locations differently when only
            // the fragment input has an interpolation qualifier.
            auto Width = Link ? 4u : S.Width;
            auto Type = S.Scalar + (Width == 1 ? "" : std::to_string(Width));
            auto Field = Name + std::to_string(Location);
            Declarations += S.Prefix + Type + " " + Field + Tag +
                std::to_string(Location) + ";\n";
            if (Input)
            {
                Copies += "    " + Type + " " + Field + " = stage_input." +
                    Field + ";\n";
                if (Point && Location == PointLocation)
                {
                    // Unit-size points: use the unsnapped projected center
                    // and the actual pixel center. Clip Y was flipped by VS.
                    auto View = Name + "Viewport";
                    Copies += "    float4 " + View +
                        " = asfloat(YukariPointStates[65]);\n    " + Field +
                        ".xy = 0.5f + (stage_input." + Position + ".xy - (" +
                        View + ".xy + (" + Field + ".xy / " + Field +
                        ".w * float2(0.5f, -0.5f) + 0.5f) * " + View +
                        ".zw));\n";
                }
            }
            else if (S.Used != (1u << Width) - 1)
            {
                Copies += "    stage_output." + Field + " = 0;\n";
            }
            Copies += S.Copies;
            Trace("SM4 signature location=%u input=%u lanes=0x%X",
                Location, Input ? 1u : 0u, S.Used);
        }
        if (First == std::string::npos)
        {
            return false;
        }
        Source.insert(First, Declarations);
        auto Entry = Input ?
            Source.find(" main(SPIRV_Cross_Input stage_input") :
            Source.rfind("SPIRV_Cross_Output stage_output;");
        auto At = Source.find(Input ? '{' : ';', Entry);
        if (At == std::string::npos)
        {
            return false;
        }
        Source.insert(At + 1, "\n" + Copies);
        return true;
    }
}
