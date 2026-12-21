/*
 * PROJECT:    Yukari
 * FILE:       Scatter.h
 * PURPOSE:    SM4 geometry stream for independent vector and lane stores
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "StorageWrites.h"
#include "StreamDomain.h"

namespace Yukari
{
    // A geometry invocation can emit at most 1024 scalar components.
    // Reserve one point outside the payload as a continuation flag. If a
    // loop emits more, replay the next window from the same input snapshot.
    inline bool MakeScatterEntry(
        VkPipeline_T& Pipeline,
        std::string& Source)
    {
        auto Entry = Source.find("[numthreads(");
        if (Entry == std::string::npos)
        {
            return false;
        }
        Source.erase(Entry);
        std::string Main = "void comp_main()";
        auto Start = Source.find(Main);
        if (Start == std::string::npos)
        {
            return false;
        }
        Points::StreamDomain().Split(Pipeline, Source, Start);
        Start = Source.find(Main);
        Source.replace(Start, Main.size(),
            "void comp_main(inout PointStream<YukariPoint> Stream)");
        if (!LowerWrites(Pipeline, Source))
        {
            return false;
        }
        Source.insert(0, "#define YUKARI_LIMIT " +
            std::to_string(Pipeline.ScatterLimit) + R"(
struct YukariPoint
{
    float4 Position : SV_Position;
    nointerpolation uint Value : TEXCOORD0;
};
static uint YukariOrdinal = 0u;
void YukariEmit(inout PointStream<YukariPoint> Stream, uint Index, uint Bits)
{
    if (Index >= YukariElements) return;
    uint Slot = YukariOrdinal++ - YukariSkip;
    if (Slot > YUKARI_LIMIT) return;
    if (Slot == YUKARI_LIMIT)
    {
        Index = YukariElements;
        Bits = 1u;
    }
    float2 Center = float2(Index % YukariWidth, Index / YukariWidth) + 0.5f;
    float2 Scale = float2(2.0f / YukariWidth, -2.0f / YukariHeight);
    YukariPoint Result;
    Result.Position = float4(Center * Scale + float2(-1, 1), 0.5f, 1.0f);
    Result.Value = Bits;
    Stream.Append(Result);
}
void YukariLane(inout PointStream<YukariPoint> Stream, uint Index, uint Bits)
{
    if (Index < YukariWritable) YukariEmit(Stream, Index, Bits);
}
)");
        AddGrid(Source, R"(
    uint YukariGroupsX;
    uint YukariFirstX;
    uint YukariFirstY;
    uint YukariSizeX;
    uint YukariSizeY;
    uint YukariWidth;
    uint YukariHeight;
    uint YukariElements;
    uint YukariGroupsY;
    uint YukariFirstZ;
    uint YukariSkip;
    uint YukariInstances;
    uint3 YukariOrigin;
)");
        Source += R"(
[maxvertexcount(YUKARI_LIMIT + 1)]
void main(point uint2 Location[1] : TEXCOORD0,
    inout PointStream<YukariPoint> Stream)
{
    // Use the actual per-draw instance domain even for group-invariant
    // shaders. Otherwise VS results can be broadcast on a replay window.
    if (Location[0].y >= YukariInstances) return;
    uint Vertex = Location[0].x;
    uint Index = YukariFirstX + Location[0].y;
    uint Row = YukariFirstY + Index / YukariGroupsX;
    uint3 Group = uint3(Index % YukariGroupsX, Row % YukariGroupsY,
        YukariFirstZ + Row / YukariGroupsY) + YukariOrigin;
)";
        if (Pipeline.StreamParts > 1)
        {
            Source += "    YukariIteration = Vertex;\n    Vertex = 0u;\n";
        }
        Source += InvocationIds(Pipeline) + "    comp_main(Stream);\n}\n";
        return true;
    }
}
