/*
 * PROJECT:    Yukari
 * FILE:       StorageWrites.h
 * PURPOSE:    Independent storage lanes and logical compute coordinates
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "Graphics.h"
#include <string>

namespace Yukari
{
    // DispatchInfo occupies c0..c27. The backend's physical grid follows
    // it. Sharing b0 leaves all twelve UBO slots and the push slot free.
    inline void AddGrid(std::string& Source, char const* Fields)
    {
        Source.insert(0, std::string(R"(
cbuffer YukariGrid : register(b0)
{
    uint3 YukariCounts;
    uint YukariOutputMask;
    uint4 YukariBytes[6];
    uint4 YukariSpecBits[8];
    uint4 YukariImages[12];
    uint3 YukariExtent;
    uint YukariWritable;
)") + Fields + "\n};\n");
    }

    inline std::string LaneIds(VkPipeline_T const& Pipeline)
    {
        std::string Text = "    uint3 Size = uint3(" +
            std::to_string(Pipeline.LocalSizeX) + "u, " +
            std::to_string(Pipeline.LocalSizeY) + "u, " +
            std::to_string(Pipeline.LocalSizeZ) + "u);\n";
        Text += "    uint3 Local = uint3(Vertex % Size.x, "
            "Vertex / Size.x % Size.y, Vertex / (Size.x * Size.y));\n";
        if (Pipeline.GlobalId)
        {
            Text += "    gl_GlobalInvocationID = Group * Size + Local;\n";
        }
        if (Pipeline.GroupId)
        {
            Text += "    gl_WorkGroupID = Group;\n";
        }
        if (Pipeline.LocalId)
        {
            Text += "    gl_LocalInvocationID = Local;\n";
        }
        if (Pipeline.LocalIndex)
        {
            Text += "    gl_LocalInvocationIndex = Vertex;\n";
        }
        return Text;
    }

    inline std::string InvocationIds(VkPipeline_T const& Pipeline)
    {
        if (Pipeline.Ordered)
        {
            if (Pipeline.SubgroupWorkers > 1)
            {
                return "    YukariPhysicalGroup = Group;\n"
                    "    YukariSubgroupBase = Vertex * " +
                    std::to_string(SubgroupWidth) + "u;\n";
            }
            return Pipeline.CheckpointWords || Pipeline.Paired ?
                "    YukariPhysicalGroup = Group;\n"
                "    YukariPhysicalLane = Vertex;\n" :
                "    YukariPhysicalGroup = Group;\n";
        }
        if (Pipeline.GroupPhases)
        {
            return Pipeline.GroupId ? "    gl_WorkGroupID = Group;\n" : "";
        }
        return LaneIds(Pipeline);
    }

    // Emit each word and each packed component separately. The scatter
    // path uses individual render target elements. CS4 uses distinct raw
    // locations followed by a GPU packing pass, never racing a word RMW.
    inline bool LowerWrites(
        VkPipeline_T const& Pipeline,
        std::string& Source)
    {
        std::string Declaration =
            "RWByteAddressBuffer YukariOutput : register(u0);";
        size_t Start = Source.find(Declaration);
        if (Start == std::string::npos)
        {
            return false;
        }
        Source.erase(Start, Declaration.size());
        bool Scatter = Pipeline.ScatterLimit != 0;
        std::string Prefix;
        std::string Parameters;
        std::string Arguments;
        if (Scatter)
        {
            Parameters = "inout PointStream<YukariPoint> Stream, ";
            Arguments = "Stream, ";
        }
        else
        {
            Prefix = Declaration;
            if (Pipeline.ImageOutput)
            {
                Prefix += R"(
void YukariLane(uint Index, uint Bits)
{
    if (Index < YukariWritable) YukariOutput.Store(Index * 4u, Bits);
}
)";
            }
            else
            {
                // Direct images need the extent for their coordinates.
                // Buffer programs use it for the output origin and count.
                Prefix += R"(
void YukariWriteWindow(
    uint Index,
    uint Bits)
{
    uint Local = Index - YukariExtent.x;
    if (Local < YukariExtent.y)
    {
        YukariOutput.Store(Local * 4u, Bits);
    }
}
void YukariLane(
    uint Index,
    uint Bits)
{
    if (Index < YukariWritable)
    {
        YukariWriteWindow(Index, Bits);
    }
}
)";
            }
        }
        if (Pipeline.CheckpointWords)
        {
            static_assert(CheckpointSlot == 61);
            Prefix += "static uint YukariPhysicalLane;\n";
            Prefix += Scatter ? R"(
Texture2D<uint> YukariSnapshot : register(t61);
uint YukariPrior(uint Index)
{
    Index += YukariSpecBits[6].x;
    return YukariSnapshot.Load(int3(Index % YukariWidth,
        Index / YukariWidth, 0));
}
)" : R"(
Buffer<uint> YukariSnapshot : register(t61);
uint YukariPrior(uint Index)
{
    return YukariSnapshot[YukariSpecBits[6].x + Index];
}
void YukariCheckpoint(uint Index, uint Bits)
{
    YukariOutput.Store((YukariSpecBits[6].x + Index) * 4u, Bits);
}
)";
            if (Scatter)
            {
                std::string Call = "YukariCheckpoint(";
                size_t At = 0;
                while ((At = Source.find(Call, At)) != std::string::npos)
                {
                    Source.replace(
                        At,
                        Call.size(),
                        "YukariEmit(Stream, YukariFirstElement + "
                        "YukariSpecBits[6].x + ");
                    ++At;
                }
            }
        }
        std::string Half = "YukariHalfLane(";
        auto Position = Source.find(Half);
        if (Position != std::string::npos)
        {
            Prefix += "void YukariHalf(" + Parameters +
                "uint Index, uint Bits)\n{\n";
            if (Pipeline.Lanes == 2)
            {
                Prefix += "    YukariLane(" + Arguments + "Index, Bits);\n";
            }
            else
            {
                Prefix += "    YukariLane(" + Arguments +
                    "Index * 2u, Bits & 255u);\n    YukariLane(" + Arguments +
                    "Index * 2u + 1u, Bits >> 8u);\n";
            }
            Prefix += "}\n";
            while (Position != std::string::npos)
            {
                Source.replace(Position, Half.size(), "YukariHalf(" + Arguments);
                Position = Source.find(Half, Position + 1);
            }
        }
        for (uint32_t N = 0; N <= 4; ++N)
        {
            std::string Width = N <= 1 ? "" : std::to_string(N);
            std::string Old = N ? "YukariOutput.Store" + Width + "(" :
                "YukariLane(";
            std::string Name = N ? "YukariStore" + Width : "YukariLane";
            std::string Call = Name + "(" + Arguments;
            Position = Source.find(Old);
            if (Position == std::string::npos)
            {
                continue;
            }
            while (Position != std::string::npos)
            {
                Source.replace(Position, Old.size(), Call);
                Position = Source.find(Old, Position + Call.size());
            }
            if (!N)
            {
                continue;
            }
            Prefix += "void " + Name + "(" + Parameters +
                "uint Address, uint" + Width + " Data)\n{\n";
            for (uint32_t Word = 0; Word < N; ++Word)
            {
                std::string Value = N == 1 ? "Data" :
                    "Data[" + std::to_string(Word) + "]";
                for (uint32_t K = 0; K < Pipeline.Lanes; ++K)
                {
                    auto Offset = Word * Pipeline.Lanes + K;
                    // R8/R16_UINT render targets saturate on overflow. The
                    // upper lanes must not affect the stored low component.
                    auto Bits = Value + " >> " +
                        std::to_string(K * 32 / Pipeline.Lanes) + "u";
                    if (K + 1 < Pipeline.Lanes)
                    {
                        Bits += Pipeline.Lanes == 2 ? " & 65535u" : " & 255u";
                    }
                    Prefix += "    YukariLane(" + Arguments + "(Address / " +
                        std::to_string(4 / Pipeline.Lanes) + "u) + " +
                        std::to_string(Offset) + "u, " + Bits + ");\n";
                }
            }
            Prefix += "}\n";
        }
        if (Source.find("YukariOutput.") != std::string::npos)
        {
            return false;
        }
        if (Pipeline.SparseJournal || Pipeline.Paired)
        {
            std::string Call = "YukariRejectJournal();";
            auto At = Source.find(Call);
            if (At == std::string::npos)
            {
                return false;
            }
            // CS4 cannot atomically set a shared rejection flag. Assign
            // one word per parallel worker, including the last group.
            std::string Flag = "YukariWritable";
            if (Pipeline.Paired)
            {
                Flag = "(YukariWritable + YukariLinear.x)";
            }
            else if (Pipeline.PartitionJournal)
            {
                Flag = "(YukariWritable + "
                    "YukariSpecBits[1].x * YukariGroupIndex())";
            }
            Source.replace(At, Call.size(), Scatter ?
                "YukariEmit(Stream, " + Flag + ", 1u);" :
                "YukariWriteWindow(" + Flag + ", 1u);");
        }
        Source.insert(0, Prefix);
        return true;
    }
}
