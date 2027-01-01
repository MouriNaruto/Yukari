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
    // One geometry invocation owns the entire group. Its private state
    // can be reconstructed from the same immutable inputs for each slice.
    // A journal batch must prove group ownership before publication.
    inline bool GroupStreams(VkPipeline_T const& Pipeline)
    {
        return Pipeline.Ordered &&
            (!Pipeline.OrderedBatch || Pipeline.PartitionJournal) &&
            Pipeline.InputCount &&
            !Pipeline.SampleCount &&
            !Pipeline.WordImages &&
            Pipeline.GroupPhases &&
            !Pipeline.CheckpointWords &&
            !Pipeline.Paired &&
            Pipeline.SubgroupWorkers == 1 &&
            Pipeline.StreamParts == 1;
    }

    // Adjacent geometry invocations may evaluate successive output slices
    // of the same independent lane against one immutable input snapshot.
    inline bool LaneStreams(VkPipeline_T const& Pipeline)
    {
        return Pipeline.SliceLanes && Pipeline.StreamParts == 1;
    }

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
        static_assert(PointExtent == 8192);
        Source.insert(0, "#define YUKARI_BOUND " +
            std::to_string(Pipeline.PointBound) + "\n#define YUKARI_LIMIT " +
            std::to_string(Pipeline.ScatterLimit) + R"(
struct YukariPoint
{
    float4 Position : SV_Position;
    nointerpolation uint Value : TEXCOORD0;
};
static uint YukariOrdinal = 0u;
static bool YukariLastStream = true;
void YukariEmit(inout PointStream<YukariPoint> Stream, uint Index, uint Bits)
{
    Index -= YukariFirstElement;
    if (Index >= YukariElements) return;
#if !YUKARI_BOUND
    uint Slot = YukariOrdinal++ - YukariSkip;
    if (Slot > YUKARI_LIMIT) return;
    if (Slot == YUKARI_LIMIT)
    {
        if (!YukariLastStream)
        {
            return;
        }
        Index = YukariElements;
        Bits = 1u;
    }
#endif
    // Only a single row can be narrower than the full texture extent.
    float2 Center = float2(Index % 8192u, Index / 8192u) + 0.5f;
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
    uint YukariStreams;
    uint YukariSizeY;
    uint YukariWidth;
    uint YukariHeight;
    uint YukariElements;
    uint YukariGroupsY;
    uint YukariFirstZ;
    uint YukariSkip;
    uint YukariInstances;
    uint3 YukariOrigin;
    uint YukariFirstElement;
)");
        Source += R"(
#if YUKARI_BOUND
[maxvertexcount(YUKARI_BOUND)]
#else
[maxvertexcount(YUKARI_LIMIT + 1)]
#endif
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
        if (GroupStreams(Pipeline))
        {
            Source += R"(
    YukariOrdinal = 0u - Vertex * YUKARI_LIMIT;
    YukariLastStream = Vertex + 1u == YukariStreams;
    Vertex = 0u;
)";
        }
        else if (LaneStreams(Pipeline))
        {
            Source += R"(
    if (YukariStreams == 2u)
    {
        uint Slice = Vertex & 1u;
        YukariOrdinal = 0u - Slice * YUKARI_LIMIT;
        YukariLastStream = Slice == 1u;
        Vertex >>= 1u;
    }
)";
        }
        else if (Pipeline.StreamParts > 1)
        {
            Source += "    YukariIteration = Vertex;\n    Vertex = 0u;\n";
        }
        Source += InvocationIds(Pipeline) + "    comp_main(Stream);\n}\n";
        return true;
    }
}
