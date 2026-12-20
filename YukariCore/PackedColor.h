/*
 * PROJECT:    Yukari
 * FILE:       PackedColor.h
 * PURPOSE:    SM4 conversion at packed color attachment boundaries
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "Graphics.h"
#include <cstdio>

namespace Yukari
{
    // Internal RGBA16_UNORM has enough precision to round-trip all three
    // formats. The Vulkan image and any compatible view still use two bytes.
    enum class ColorPass
    {
        Clear,
        Expand,
        Pack,
        VolumePack,
        Filter,
        VolumeFilter,
        Sample,
        Resolve
    };

    inline VkResult CompileColorPass(NativeDevice const& Native,
        uint32_t Layout, ColorPass Pass, ComPtr<ID3DBlob>& Code)
    {
        constexpr char Header[] = R"(
static const uint4 Bits = uint4(%s);
static const uint4 Mask = uint4(%s);
uint Pack(float4 c)
{
    uint4 channels = uint4(round(saturate(c) * float4(Mask))) << Bits;
    return (channels.r | channels.g | channels.b | channels.a) & 65535u;
}
float4 Expand(uint word)
{
    // RGB565 uses an implicit alpha of one, just above the word.
    return float4(((word | 65536u) >> Bits) & Mask) / float4(Mask);
}
cbuffer Map : register(b13) { float4 origin; float4 scale; };
SamplerState state : register(s0);
%s
%s main(float4 p : SV_Position) : SV_Target
{
    float2 uv = origin.xy + (p.xy - origin.zw) * scale.xy;
    int2 q = int2(uv);
    return %s;
}
)";
        char const* Resource = "";
        char const* Type = "float4";
        char const* Value = nullptr;
        switch (Pass)
        {
        case ColorPass::Clear:
            Value = "Expand(Pack(origin))";
            break;
        case ColorPass::Expand:
            Resource = "Texture2D<uint> tex : register(t0);";
            Value = "Expand(tex.Load(int3(q, 0)))";
            break;
        case ColorPass::Pack:
            Resource = "Texture2D<float4> tex : register(t0);";
            Value = "Pack(tex.Load(int3(q, 0)))";
            Type = "uint";
            break;
        case ColorPass::VolumePack:
            Resource = "Texture3D<float4> tex : register(t0);";
            Value = "Pack(tex.Load(int4(q, int(scale.z), 0)))";
            Type = "uint";
            break;
        case ColorPass::Filter:
            Resource = "Texture2D<float4> tex : register(t0);";
            Value = "Expand(Pack(tex.SampleLevel(state, uv, 0)))";
            break;
        case ColorPass::VolumeFilter:
            Resource = "Texture3D<float4> tex : register(t0);";
            Value = "Expand(Pack(tex.SampleLevel(state, "
                "float3(uv, scale.z), 0)))";
            break;
        case ColorPass::Sample:
            Resource = "Texture2DMS<float4, 4> tex : register(t0);";
            Value = "Expand(Pack(scale.w == 0 ? tex.Load(q, 0) : "
                "scale.w == 1 ? tex.Load(q, 1) : "
                "scale.w == 2 ? tex.Load(q, 2) : tex.Load(q, 3)))";
            break;
        case ColorPass::Resolve:
            Resource = "Texture2DMS<float4, 4> tex : register(t0);";
            Value = "Expand(Pack(0.25f * (tex.Load(q, 0) + tex.Load(q, 1) + "
                "tex.Load(q, 2) + tex.Load(q, 3))))";
            break;
        default:
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        auto Bits = Layout == 1 ? "11,5,0,16" : Layout == 2 ? "10,5,0,15" :
            "4,8,12,0";
        auto Mask = Layout == 1 ? "31,63,31,1" : Layout == 2 ? "31,31,31,1" :
            "15,15,15,15";
        char Text[2048];
        int Length = ::sprintf_s(Text, Header, Bits, Mask, Resource, Type,
            Value);
        if (Length < 0)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        Trace("SM4 packed layout=%u operation=%u", Layout,
            static_cast<uint32_t>(Pass));
        return CompileGraphicsShader(Native, VK_SHADER_STAGE_FRAGMENT_BIT,
            Text, Length, Code);
    }

    // R9G9B9E5 is a sampled format with no native render target. Generate
    // its clear word in an integer render target. A mantissa rounding up
    // to 512 requires a shared exponent increment before rounding RGB.
    constexpr char SharedClear[] = R"(
cbuffer Color : register(b13) { float4 value; };
uint main() : SV_Target
{
    float3 c = clamp(value.rgb, 0.0f, 65408.0f);
    float peak = max(max(c.r, c.g), c.b);
    uint e = max(111u, asuint(peak) >> 23u) - 111u;
    float scale = asfloat((151u - e) << 23u);
    if (peak * scale >= 511.5f)
    {
        e++;
        scale *= 0.5f;
    }
    uint3 bits = uint3(c * scale + 0.5f);
    return bits.x | (bits.y << 9u) | (bits.z << 18u) | (e << 27u);
}
)";
}
