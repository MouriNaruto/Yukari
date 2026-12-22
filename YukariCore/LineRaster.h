/*
 * PROJECT:    Yukari
 * FILE:       LineRaster.h
 * PURPOSE:    Rectangular multisample rasterization of unit-width lines
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "Graphics.h"
#include <string>

namespace Yukari
{
    // A D3D multisample line need not cover a one-pixel rectangle. Form
    // the two triangles in viewport space, but emit clip coordinates so
    // clipping, depth and perspective interpolation stay on the GPU.
    inline VkResult CompileLineRasterizer(
        NativeDevice const& Native,
        VkPipelineCache Cache,
        VkPipeline_T const& Pipeline,
        std::string const& Vertex,
        GeneratedStages& Stages)
    {
        auto Start = Vertex.find("struct SPIRV_Cross_Output\n");
        auto End = Vertex.find("};", Start);
        if (End == std::string::npos ||
            Vertex.find(" gl_Position : SV_Position;", Start) >= End)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        // Reuse the ordered, packed VS signature, including unused lanes.
        auto Shader = Vertex.substr(Start, End + 2 - Start);
        if (Stages.PrimitiveId)
        {
            Shader += "\n#define YUKARI_PRIMITIVE_ID\n";
        }
        if (Stages.FragmentPosition)
        {
            Shader += "\n#define YUKARI_KEEP_RECIPROCAL_W\n";
        }
        Shader += R"(
cbuffer YukariLineViewport : register(b0)
{
    float2 Size;
};
struct YukariLineVertex
{
    SPIRV_Cross_Output Vertex;
#ifdef YUKARI_PRIMITIVE_ID
    uint Primitive : SV_PrimitiveID;
#endif
};
[maxvertexcount(6)]
void main(line SPIRV_Cross_Output Segment[2],
#ifdef YUKARI_PRIMITIVE_ID
    uint Primitive : SV_PrimitiveID,
#endif
    inout TriangleStream<YukariLineVertex> Stream)
{
    float4 A = Segment[0].gl_Position;
    float4 B = Segment[1].gl_Position;
#ifndef YUKARI_KEEP_RECIPROCAL_W
    // Some rasterizers clip tiny positive W. A common power of two
    // preserves clip planes, depth and perspective weights, but not the
    // absolute fragment reciprocal W. Never do this if it is observable.
    float4 Bounds = max(abs(A), abs(B));
    float Largest = max(max(Bounds.x, Bounds.y), max(Bounds.z, Bounds.w));
    if (Largest > 0.0f && Largest < 1.0f)
    {
        float Factor = asfloat(0x7f000000u - (asuint(Largest) & 0x7f800000u));
        A *= Factor;
        B *= Factor;
    }
#endif
    // Normalize only the directions independently before the cross products.
    float MaxA = max(max(abs(A.x), abs(A.y)), abs(A.w));
    float MaxB = max(max(abs(B.x), abs(B.y)), abs(B.w));
    if (!(MaxA > 0.0f && MaxB > 0.0f) || (A.w <= 0.0f && B.w <= 0.0f)) return;
    precise float3 U = A.xyw / MaxA;
    precise float3 V = B.xyw / MaxB;
    float2 Direction = (V.xy * U.z - U.xy * V.z) * Size;
    float Scale = max(abs(Direction.x), abs(Direction.y));
    if (!(Scale > 0.0f)) return;
    Direction /= Scale;
    float2 Normal = float2(-Direction.y, Direction.x);
    float2 HalfWidth = normalize(Normal) / Size;
    YukariLineVertex First, Last;
    First.Vertex = Segment[0];
    Last.Vertex = Segment[1];
    First.Vertex.gl_Position = A;
    Last.Vertex.gl_Position = B;
#ifdef YUKARI_PRIMITIVE_ID
    First.Primitive = Last.Primitive = Primitive;
#endif
    First.Vertex.gl_Position.xy = A.xy + HalfWidth * A.w;
    Stream.Append(First);
    First.Vertex.gl_Position.xy = A.xy - HalfWidth * A.w;
    Stream.Append(First);
    Last.Vertex.gl_Position.xy = B.xy - HalfWidth * B.w;
    Stream.Append(Last);
    Stream.RestartStrip();
    // Keep the first endpoint as provoking vertex of both triangles.
    First.Vertex.gl_Position.xy = A.xy + HalfWidth * A.w;
    Stream.Append(First);
    Stream.Append(Last);
    Last.Vertex.gl_Position.xy = B.xy + HalfWidth * B.w;
    Stream.Append(Last);
}
)";
        return CompileCached(Native, Cache, Pipeline.CachedOnly,
            VK_SHADER_STAGE_GEOMETRY_BIT, Shader.data(), Shader.size(),
            Stages.Lines);
    }
}
