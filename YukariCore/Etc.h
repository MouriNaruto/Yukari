/*
 * PROJECT:    Yukari
 * FILE:       Etc.h
 * PURPOSE:    Decode ETC2 and EAC blocks to typed SM4 sampling surfaces
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "Graphics.h"
#include <cstdio>

namespace Yukari
{
    // The raw texture stores two or four little-endian words per 4x4
    // block. ETC bit numbering starts at the right of a big-endian block.
    // Decode to encoded RGB bytes; only the sampled SRV applies sRGB.
    inline VkResult CompileEtc(NativeDevice const& Native, uint32_t Kind,
        ComPtr<ID3DBlob>& Code)
    {
        constexpr char Program[] = R"(
Texture2D<uint4> blocks : register(t0);
static const uint kind = %uu;

uint4 ReverseBytes(uint4 v)
{
    v = ((v & 0x00ff00ffu) << 8u) | ((v >> 8u) & 0x00ff00ffu);
    return (v << 16u) | (v >> 16u);
}

float Eac(uint2 w, uint i, bool alpha, bool negative)
{
    // Four magnitudes per row. The other half of the codebook is the
    // bitwise complement. A selector can straddle both 32-bit words.
    static const uint rows[16] = {
        0xe852u, 0xc962u, 0xc741u, 0xc531u, 0xb752u, 0xa862u, 0xa763u, 0xa742u,
        0x9751u, 0x9741u, 0x9731u, 0x9641u, 0x9632u, 0x9210u, 0x8753u, 0x8642u
    };
    uint shift = 45u - 3u * i;
    uint bits = shift >= 16u ? (w.x << 16u) | (w.y >> 16u) : w.y;
    uint index = (bits >> (shift >= 16u ? shift - 16u : shift)) & 7u;
    uint row = rows[(w.x >> 16u) & 15u];
    int delta = int((row >> (4u * (index & 3u))) & 15u);
    if (index < 4u) delta = -1 - delta;
    int gain = int((w.x >> 20u) & 15u);
    int base = int(w.x >> 24u);
    if (alpha) return saturate(float(base + delta * gain) / 255.0f);
    int add = delta * max(1, gain * 8);
    if (negative)
    {
        base = max(-127, asint(w.x) >> 24u);
        return clamp(float(8 * base + add) / 1023.0f, -1.0f, 1.0f);
    }
    return saturate(float(8 * base + 4 + add) / 2047.0f);
}

int3 Expand676(uint3 c)
{
    return int3((c << uint3(2, 1, 2)) | (c >> uint3(4, 6, 4)));
}

float4 Etc(uint h, uint l, uint2 p, uint i, bool punch)
{
    static const int steps[8] = { 3, 6, 11, 16, 23, 32, 41, 64 };
    static const int2 modifiers[8] = {
        int2(2,8), int2(5,17), int2(9,29), int2(13,42),
        int2(18,60), int2(24,80), int2(33,106), int2(47,183)
    };
    bool opaque = (h & 2u) != 0u;
    bool individual = !punch && !opaque;
    bool cut = punch && !opaque;
    uint s = ((l >> i) & 1u) | ((l >> (15u + i)) & 2u);
    uint3 bytes = (h >> uint3(24,16,8)) & 255u;
    int3 a = int3(bytes >> 3u);
    int3 b = a + (asint(bytes << 29u) >> 29u);
    bool3 invalid = uint3(b) > 31u;
    int3 rgb;
    if (individual || !any(invalid))
    {
        bool second = ((h & 1u) != 0u ? p.y : p.x) >= 2u;
        uint k = (h >> (second ? 2u : 5u)) & 7u;
        int d = (s & 1u) != 0u ? modifiers[k].y : cut ? 0 : modifiers[k].x;
        int3 base = second ? b : a;
        rgb = individual ? int3(second ? bytes & 15u : bytes >> 4u) * 17 :
            (base << 3u) | (base >> 2u);
        rgb += s < 2u ? d : -d;
    }
    else if (invalid.x)
    {
        // Red overflow selects the T palette.
        uint red = ((h >> 25u) & 12u) | ((h >> 24u) & 3u);
        int3 c = int3(red, (h >> 20u) & 15u, (h >> 16u) & 15u);
        int3 t = int3((h >> uint3(12,8,4)) & 15u);
        int d = steps[((h >> 1u) & 6u) | (h & 1u)];
        rgb = s == 0u ? c * 17 : t * 17 + (2 - int(s)) * d;
    }
    else if (invalid.y)
    {
        // Green overflow selects H. Lexicographic endpoint order is
        // the low bit of the distance code.
        uint x = ((h >> 19u) & 0xfe0u) | ((h >> 16u) & 0x18u) |
            ((h >> 15u) & 7u);
        uint y = (h >> 3u) & 0xfffu;
        uint k = (h & 4u) | ((h & 1u) << 1u) | uint(x >= y);
        int3 c = int3(((s < 2u ? x : y) >> uint3(8,4,0)) & 15u);
        rgb = 17 * c + ((s & 1u) != 0u ? -steps[k] : steps[k]);
    }
    else
    {
        // Planar mode has no transparency selectors.
        int3 o = Expand676(uint3((h >> 25u) & 63u,
            ((h >> 18u) & 64u) | ((h >> 17u) & 63u),
            ((h >> 11u) & 32u) | ((h >> 8u) & 24u) | ((h >> 7u) & 7u)));
        int3 u = Expand676(uint3(((h >> 1u) & 62u) | (h & 1u),
            l >> 25u, (l >> 19u) & 63u));
        int3 v = Expand676((l >> uint3(13,6,0)) & uint3(63,127,63));
        rgb = o + ((int(p.x) * (u - o) + int(p.y) * (v - o) + 2) >> 2u);
        cut = false;
    }
    return cut && s == 2u ? 0.0f : float4(saturate(float3(rgb) / 255.0f), 1);
}

float4 main(float4 position : SV_Position) : SV_Target
{
    uint2 pixel = uint2(position.xy);
    uint4 w = ReverseBytes(blocks.Load(int3(pixel >> 2u, 0)));
    uint2 p = pixel & 3u;
    uint i = p.x * 4u + p.y;
    if (kind < 4u) return Etc(w.x, w.y, p, i, kind >= 2u);
    if (kind < 6u)
    {
        float4 c = Etc(w.z, w.w, p, i, false);
        c.a = Eac(w.xy, i, true, false);
        return c;
    }
    bool negative = (kind & 1u) != 0u;
    float r = Eac(w.xy, i, false, negative);
    float g = kind < 8u ? 0.0f : Eac(w.zw, i, false, negative);
    return float4(r, g, 0, 1);
}
)";
        char Text[sizeof(Program) + 16];
        int Length = ::sprintf_s(Text, Program, Kind);
        if (Length < 0)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        return CompileGraphicsShader(Native, VK_SHADER_STAGE_FRAGMENT_BIT,
            Text, Length, Code);
    }
}
