/*
 * PROJECT:    Yukari
 * FILE:       StreamDomain.h
 * PURPOSE:    Split independent snapshot-to-point loops into primitives
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "Graphics.h"
#include <charconv>
#include <string_view>

namespace Yukari::Points
{
    // A GS can stream only a small number of words. Replaying an entire
    // copy for every window is quadratic. Prove a perfect loop nest with
    // a single store from an immutable input, and give each iteration its
    // own primitive in the original order. Other programs retain replay.
    class StreamDomain
    {
        std::string_view Rest;
        struct Axis
        {
            std::string Name;
            uint32_t Count;
            bool Unsigned;
        };
        Axis Axes[3] = {};
        uint32_t Rank = 0;
        uint32_t Size = 1;

        bool Take(std::string_view Token)
        {
            auto Start = Rest.find_first_not_of(" \n\t");
            if (Start == Rest.npos ||
                Rest.substr(Start, Token.size()) != Token)
            {
                return false;
            }
            Rest.remove_prefix(Start + Token.size());
            return true;
        }

        bool Number(uint32_t& Value)
        {
            auto End = Rest.data() + Rest.size();
            auto Parsed = std::from_chars(Rest.data(), End, Value);
            if (Parsed.ec != std::errc())
            {
                return false;
            }
            Rest.remove_prefix(Parsed.ptr - Rest.data());
            Take("u");
            return true;
        }

        bool Domain()
        {
            while (Take("for ("))
            {
                if (Rank >= ARRAYSIZE(Axes))
                {
                    return false;
                }
                auto& A = Axes[Rank];
                A.Unsigned = Take("uint ");
                if (!A.Unsigned && !Take("int "))
                {
                    return false;
                }
                auto N = Rest.find(' ');
                if (!N || N > 256)
                {
                    return false;
                }
                A.Name = Rest.substr(0, N);
                for (uint32_t I = 0; I < Rank; ++I)
                {
                    if (Axes[I].Name == A.Name)
                    {
                        return false;
                    }
                }
                Rest.remove_prefix(N);
                if (!Take("= 0") || (A.Unsigned && !Take("u")) ||
                    !Take(";") || !Take(A.Name + " < ") || !Number(A.Count) ||
                    !A.Count || A.Count > BatchInvocations / Size ||
                    !Take(";") || !Take(A.Name + "++)") || !Take("{"))
                {
                    return false;
                }
                Size *= A.Count;
                ++Rank;
            }
            return Rank != 0;
        }

        bool Address(uint32_t Width)
        {
            if (Take("YukariPixel"))
            {
                uint32_t Binding;
                if (!Number(Binding) || !Take("(") || (Rank > 1 &&
                    !Take("int" + std::to_string(Rank) + "(")))
                {
                    return false;
                }
                for (uint32_t I = Rank; I; --I)
                {
                    if ((I != Rank && !Take(",")) || !Take(Axes[I - 1].Name))
                    {
                        return false;
                    }
                }
                return (Rank == 1 || Take(")")) && Take(")");
            }
            uint32_t Stride, Offset;
            return Rank == 1 && Take(Axes[0].Name + " * ") &&
                Number(Stride) && Stride >= Width * 4 && !(Stride % 4) &&
                Take("+ ") && Number(Offset) && !(Offset % 4) &&
                uint64_t(Size - 1) * Stride + Offset + Width * 4 <=
                    MaxResourceBytes;
        }

    public:
        void Split(VkPipeline_T& Pipeline, std::string& Source, size_t Start)
        {
            if (Pipeline.LocalSizeX != 1 || Pipeline.LocalSizeY != 1 ||
                Pipeline.LocalSizeZ != 1 || Pipeline.GroupPhases ||
                Pipeline.CheckpointWords || Pipeline.MaskedStores ||
                Pipeline.Lanes != 1 || Pipeline.AliasCount ||
                Pipeline.PrivateWords || Pipeline.InputCount != 1 ||
                Source.find("YukariIteration") != std::string::npos)
            {
                return;
            }
            Rest = std::string_view(Source).substr(Start);
            if (!Take("void comp_main()") || !Take("{") || !Domain() ||
                !Take("YukariOutput.Store"))
            {
                return;
            }
            auto Store = Rest.data() - Source.data() -
                (sizeof("YukariOutput.Store") - 1);
            uint32_t Width = 1;
            if (!Rest.empty() && Rest.front() != '(' && !Number(Width))
            {
                return;
            }
            if (!Width || Width > 4 || Size * Width <= Pipeline.ScatterLimit ||
                !Take("(") || !Address(Width) || !Take(","))
            {
                return;
            }
            uint32_t Wraps = 0;
            while (Take("asuint(") || Take("asfloat(") || Take("asint("))
            {
                ++Wraps;
            }
            auto Read = Width == 1 ? "Read(" :
                "Read" + std::to_string(Width) + "(";
            if (!Take("YukariData0") || !Take(Read) || !Address(Width) ||
                !Take(")"))
            {
                return;
            }
            for (uint32_t I = 0; I < Wraps; ++I)
            {
                if (!Take(")"))
                {
                    return;
                }
            }
            if (!Take(");"))
            {
                return;
            }
            auto End = Rest.data() - Source.data();
            for (uint32_t I = 0; I <= Rank; ++I)
            {
                if (!Take("}"))
                {
                    return;
                }
            }
            std::string Code = "static uint YukariIteration;\n"
                "void comp_main()\n{\n";
            uint32_t Step = 1;
            for (uint32_t I = Rank; I; --I)
            {
                auto const& A = Axes[I - 1];
                std::string Type = A.Unsigned ? "uint" : "int";
                Code += "    " + Type + " " + A.Name + " = " + Type +
                    "((YukariIteration / " + std::to_string(Step) + "u) % " +
                    std::to_string(A.Count) + "u);\n";
                Step *= A.Count;
            }
            Code += "    " + Source.substr(Store, End - Store) + "\n}";
            Source.replace(Start, Source.size() - Rest.size() - Start, Code);
            Pipeline.StreamParts = Size;
            Pipeline.ScatterLimit = Width;
            Trace("Point domain axes=%u primitives=%u words=%u", Rank, Size,
                Width);
        }
    };
}
