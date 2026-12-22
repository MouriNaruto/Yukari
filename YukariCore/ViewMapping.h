/*
 * PROJECT:    Yukari
 * FILE:       ViewMapping.h
 * PURPOSE:    Dynamic image-view channels and unnormalized coordinates
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "Graphics.h"
#include "TextureLod.h"
#include <cctype>
#include <cstdlib>
#include <string>

namespace Yukari
{
    // Apply the view permutation to the typed result, after filtering and
    // border selection. The table is indexed by SRV, not by sampler. In
    // particular the same sampler can serve differently mapped images.
    class ViewMapping
    {
    private:
        using String = std::string;
        static constexpr auto None = String::npos;

        static size_t Delimiter(String const& Source, size_t Start,
            bool Comma = false)
        {
            uint32_t Depth = 0;
            for (auto I = Start; I < Source.size(); ++I)
            {
                auto C = Source[I];
                if (C == '(' || C == '[')
                {
                    ++Depth;
                }
                else if (C == ')' || C == ']')
                {
                    if (!Depth)
                    {
                        return I;
                    }
                    --Depth;
                }
                else if (Comma && C == ',' && !Depth)
                {
                    return I;
                }
                else if (C == ';')
                {
                    break;
                }
            }
            return None;
        }

        static bool Register(String const& Source, size_t Start,
            uint32_t& Slot)
        {
            auto First = Source.c_str() + Start;
            char* Last = nullptr;
            Slot = ::strtoul(First, &Last, 10);
            return First != Last && *Last == ')';
        }

        static bool SamplerRegister(
            String const& Source,
            size_t Open,
            size_t& First,
            uint32_t& Slot)
        {
            First = Delimiter(Source, Open + 1, true);
            if (First == None || Source[First] != ',')
            {
                return false;
            }
            auto Sampler = Source.substr(Open + 1, First - Open - 1);
            auto Binding = " " + Sampler + " : register(s";
            auto At = Source.find(Binding);
            return At != None && Register(Source, At + Binding.size(), Slot) &&
                Slot < SamplerSlots;
        }

        static void Coordinates(String& Source, size_t Open,
            String const& Index, StageMap& Pipeline)
        {
            size_t First;
            uint32_t Slot;
            if (!SamplerRegister(Source, Open, First, Slot))
            {
                return;
            }
            auto End = Delimiter(Source, First + 1, true);
            if (End != None)
            {
                Pipeline.CoordinateMask |= 1u << Slot;
                Source.insert(End, ", " + Index + ", " +
                    std::to_string(Slot) + "u)");
                Source.insert(First + 1, " YukariCoords(");
            }
        }

        // Cross emits one HLSL scalar followed by a splat. Vulkan needs
        // the accessed level and the unclamped lambda, not two copies of
        // the D3D sampler's clamped result.
        static bool QueryLod(
            String& Source,
            size_t Start,
            size_t Open,
            String const& Index,
            size_t& Next)
        {
            size_t First;
            uint32_t Slot;
            if (!SamplerRegister(Source, Open, First, Slot))
            {
                return false;
            }
            auto Head = Source.rfind("float ", Start);
            auto Close = Delimiter(Source, First + 1);
            if (Head == None || Head + 9 >= Start ||
                Source.compare(Start - 3, 3, " = ") || Close == None ||
                Source.compare(Close, 2, ");"))
            {
                return false;
            }
            auto Temp = Source.substr(Head + 6, Start - Head - 9);
            auto Line = Source.find_first_not_of(" \n", Close + 2);
            auto Splat = " = " + Temp + ".xx;";
            auto Assign = Source.find(Splat, Line);
            if (Line == None || Source.compare(Line, 7, "float2 ") ||
                Assign == None || Source.find('\n', Line) < Assign)
            {
                return false;
            }
            auto Value = Source.substr(First + 1, Close - First - 1);
            auto Call = Source.substr(Line, Assign - Line) +
                " = YukariQueryLod(" + Value + ", " + Index + ", " +
                std::to_string(Slot) + "u);";
            Source.replace(Head, Assign + Splat.size() - Head, Call);
            Next = Head + Call.size();
            return true;
        }

        static bool Access(
            String& Source,
            StageMap& Pipeline,
            String const& Name,
            uint32_t Slot,
            bool Normalize,
            bool ArrayShadow,
            bool Cube,
            uint32_t& Shadows)
        {
            size_t At = 0;
            while ((At = Source.find(Name, At)) != None)
            {
                auto Start = At;
                At += Name.size();
                if (Start && (Source[Start - 1] == '_' ||
                    ::isalnum(static_cast<unsigned char>(Source[Start - 1]))))
                {
                    continue;
                }
                auto Index = std::to_string(SamplerSlots + Slot) + "u";
                if (Source[At] == '[')
                {
                    auto End = Delimiter(Source, At + 1);
                    if (End == None)
                    {
                        continue;
                    }
                    Index += " + uint(" + Source.substr(At + 1, End - At - 1) +
                        ")";
                    At = End + 1;
                }
                // Integer point calls have already been lowered to helpers
                // by SampleCompiler. Map their border returns as well.
                bool Point = Name.find("YukariInteger") == 0 &&
                    Source.compare(At, 6, "Sample") == 0;
                if (!Point && Source[At] != '.')
                {
                    continue;
                }
                auto Begin = Point ? At : At + 1;
                auto Open = Source.find_first_of("(;\n", Begin);
                if (Open == None || Source[Open] != '(' || (Point &&
                    Source.compare(Open + 1, Name.size(), Name)))
                {
                    continue;
                }
                auto Method = Source.substr(Begin, Open - Begin);
                if (((ArrayShadow || Cube) && Method == "SampleCmp") ||
                    Method == "YukariCmpLod" || Method == "YukariCmpGrad")
                {
                    size_t First;
                    uint32_t State;
                    if (!SamplerRegister(Source, Open, First, State))
                    {
                        return false;
                    }
                    if (Cube)
                    {
                        Method = Method == "SampleCmp" ? "YukariFaceShadow" :
                            Method == "YukariCmpGrad" ? "YukariFaceGrad" :
                            "YukariFaceLod";
                    }
                    else if (Method == "SampleCmp")
                    {
                        Method = "YukariArrayShadow";
                    }
                    Shadows |= Cube ? 6u : Normalize ? 1u : 2u;
                    Trace("Depth comparison %s t%u s%u", Method.c_str(),
                        Slot, State);
                    auto Call = Method + "(" +
                        Source.substr(Start, At - Start) + ", " + Index +
                        ", " + std::to_string(State) + "u";
                    Source.replace(Start, First - Start, Call);
                    At = Start + Call.size();
                    Pipeline.ViewTable = true;
                    continue;
                }
                if (Method == "CalculateLevelOfDetail")
                {
                    if (!QueryLod(Source, Start, Open, Index, At))
                    {
                        return false;
                    }
                    Pipeline.ViewTable = true;
                    continue;
                }
                if (Method != "Sample" && Method != "SampleLevel" &&
                    Method != "SampleBias" && Method != "SampleGrad" &&
                    Method != "Load")
                {
                    continue;
                }
                if (Normalize && Method != "Load" && !Point)
                {
                    Coordinates(Source, Open, Index, Pipeline);
                }
                auto Close = Delimiter(Source, Open + 1);
                if (Close == None)
                {
                    return false;
                }
                String Prefix = "YukariChannels(";
                Source.insert(Close + 1, ", " + Index + ")");
                Source.insert(Start, Prefix);
                At = Open + Prefix.size() + 1;
                Pipeline.ViewTable = true;
            }
            return true;
        }

    public:
        // A loop with texture-dependent coordinates can require implicit
        // derivatives in divergent flow (FXC X3570). A single mip and equal
        // min/mag filters make the footprint immaterial. Both constraints
        // must be checked against the actual view and sampler at each draw.
        static bool SingleLevel(String& Source, StageMap& Pipeline)
        {
            if (Pipeline.SampleCount != 1 || Pipeline.ArrayLength[0] ||
                Pipeline.SamplerCount || Pipeline.SeparateImages ||
                Pipeline.CoordinateMask != 1 ||
                Source.find("Texture2D<float4> ") == None)
            {
                return false;
            }
            auto Start = Source.find("void frag_main()\n{");
            auto At = std::min(Source.find("for (", Start),
                Source.find("while (", Start));
            bool Changed = false;
            while ((At = Source.find(".Sample(", At)) != None)
            {
                size_t First;
                uint32_t State;
                if (!SamplerRegister(Source, At + 7, First, State) || State ||
                    Source.compare(First, 15, ", YukariCoords("))
                {
                    return false;
                }
                auto Close = Delimiter(Source, First + 1, true);
                if (Close == None)
                {
                    return false;
                }
                Source.insert(Close, ", 0.0f");
                Source.insert(At + 7, "Level");
                Changed = true;
            }
            Pipeline.SingleLevel = Changed;
            return Changed;
        }

        static bool Apply(
            String& Source,
            StageMap& Pipeline,
            bool Compute,
            bool LegacyPixel = false)
        {
            auto First = Compute ? FirstTexture : 0u;
            auto Count = Compute ? SamplerSlots : FirstRead;
            uint32_t Shadows = 0;
            String const Marker = " : register(t";
            size_t At = 0;
            while ((At = Source.find(Marker, At)) != None)
            {
                auto NameEnd = At;
                At += Marker.size();
                uint32_t Slot;
                if (!Register(Source, At, Slot) || Slot < First ||
                    Slot >= First + Count)
                {
                    continue;
                }
                auto Line = Source.rfind('\n', NameEnd) + 1;
                auto Start = Source.rfind(' ', NameEnd - 1) + 1;
                bool Texels = !Source.compare(Line, 7, "Buffer<");
                if (Start <= Line || (!Texels && Source.compare(Line, 7,
                    "Texture")))
                {
                    continue;
                }
                auto Type = Source.substr(Line, Start - Line);
                auto Name = Source.substr(Start, NameEnd - Start);
                Name.resize(Name.find('[') == None ? Name.size() :
                    Name.find('['));
                bool Multi = Type.find("Texture2DMS") == 0;
                if (Texels || Multi)
                {
                    // SM4.0 cannot query an MS resource in the vertex stage.
                    // Buffer.GetDimensions requires SM5. Use the bound view,
                    // never the containing allocation or the rasterizer state.
                    auto Find = "spvTextureSize(" + Name + ", ";
                    String Function = Texels ? "YukariTexels(" :
                        Type.find("Array") == None ? "YukariMSSize(" :
                        "YukariMSArraySize(";
                    auto Call = Function +
                        std::to_string(SamplerSlots + Slot - First) + "u, ";
                    size_t Pos = At;
                    while ((Pos = Source.find(Find, Pos)) != None)
                    {
                        Source.replace(Pos, Find.size(), Call);
                        Pos += Call.size();
                        Pipeline.ViewTable = true;
                    }
                    if (Texels)
                    {
                        continue;
                    }
                }
                bool Normalize = Type.find("Texture1D<") == 0 ||
                    Type.find("Texture2D<") == 0;
                bool Shadow = LegacyPixel &&
                    Type.find("Texture2DArray<float4>") == 0;
                bool Cube = Type.find("TextureCube") == 0 &&
                    Source.find(Name + ".YukariCmp") != None;
                if (Cube)
                {
                    // TextureCube has no per-face Load. Select an array of
                    // the view's faces in this stage only.
                    Pipeline.FaceViews |= uint64_t(1) << (Slot - First);
                    String Faces = "Texture2DArray<float4> ";
                    Source.replace(Line, Type.size(), Faces);
                    At = At - Type.size() + Faces.size();
                }
                if (!Name.empty() && !Access(Source, Pipeline, Name,
                    Slot - First, Normalize, Shadow, Cube, Shadows))
                {
                    return false;
                }
            }
            if (!Pipeline.ViewTable)
            {
                return true;
            }
            String Body;
            if (!Pipeline.PointMask)
            {
                Body = "Buffer<uint4> YukariPointStates : register(t" +
                    std::to_string(PointSlot) + ");\n";
            }
            else
            {
                // Declare the shared table before both sets of helpers.
                auto Begin = Source.find("Buffer<uint4> YukariPointStates");
                auto End = Source.find(';', Begin);
                if (End == None)
                {
                    return false;
                }
                Body = Source.substr(Begin, End + 1 - Begin) + "\n";
                Source.erase(Begin, End + 1 - Begin);
            }
            for (String Type : { "float4", "uint4", "int4" })
            {
                Body += Type + " YukariChannels(" + Type + " V, uint I)\n{\n"
                    "    uint4 View = YukariPointStates[I];\n"
                    "    uint M = View.x;\n"
                    "    View.w &= 7u;\n"
                    "    if (View.w == 1u) V.y = 0;\n"
                    "    if (View.w <= 2u) V.z = 0;\n"
                    "    if (View.w <= 3u) V.w = 1;\n"
                    "    uint4 C = (M.xxxx >> uint4(0, 3, 6, 9)) & 7u;\n"
                    "    return C == 0u ? V : C == 1u ? (" + Type + ")0 :\n"
                    "        C == 2u ? (" + Type + ")1 : C == 3u ? V.xxxx :\n"
                    "        C == 4u ? V.yyyy : C == 5u ? V.zzzz : V.wwww;\n"
                    "}\n";
            }
            Body += R"(
uint YukariTexels(uint I, uint Level, out uint Param)
{
    Param = 0u;
    return YukariPointStates[I].y;
}
uint3 YukariMSArraySize(uint I, uint Level, out uint Samples)
{
    uint4 View = YukariPointStates[I];
    Samples = View.x >> 16u;
    return uint3(View.yz, (View.w >> 4u) & 4095u);
}
uint2 YukariMSSize(uint I, uint Level, out uint Samples)
{
    return YukariMSArraySize(I, Level, Samples).xy;
}
float YukariCoords(float U, uint I, uint S)
{
    return (YukariPointStates[S].x & 512u) ?
        U / float(YukariPointStates[I].y) : U;
}
float2 YukariCoords(float2 UV, uint I, uint S)
{
    return (YukariPointStates[S].x & 512u) ?
        UV / float2(YukariPointStates[I].yz) : UV;
}
)";
            if (Shadows || Source.find("YukariQueryLod(") != None)
            {
                Body += TextureLod;
            }
            if (Shadows & 1u)
            {
                Body += PlaneComparison;
                Body += DepthComparison;
            }
            if (Shadows & 4u)
            {
                Body += CubeProjection;
                Body += "#define YKCube 1\n";
            }
            if (Shadows & 2u)
            {
                Body += ArrayComparison;
                Body += DepthComparison;
            }
            if (Shadows & 4u)
            {
                Body += CubeComparison;
            }
            Source.insert(0, Body);
            return true;
        }
    };
}
