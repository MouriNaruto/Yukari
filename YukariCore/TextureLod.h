/*
 * PROJECT:    Yukari
 * FILE:       TextureLod.h
 * PURPOSE:    Fragment LOD queries and SM4.0 array depth comparisons
 *
 * LICENSE:    The MIT License
 */

#pragma once

namespace Yukari
{
    // Evaluate derivatives before face selection. For a cube the sign and
    // orientation of the two projected axes do not affect their norm.
    constexpr char TextureLod[] = R"(
float2 YukariQueryLod(float3 P, uint I, uint S)
{
    uint4 View = YukariPointStates[I];
    uint4 State = YukariPointStates[S];
    float3 Dx = ddx(P);
    float3 Dy = ddy(P);
    if (View.w & 8u)
    {
        float3 A = abs(P);
        if (A.x >= A.y && A.x >= A.z)
        {
            P = P.yzx;
            Dx = Dx.yzx;
            Dy = Dy.yzx;
        }
        else if (A.y >= A.z)
        {
            P = P.zxy;
            Dx = Dx.zxy;
            Dy = Dy.zxy;
        }
        float Major = (P.z < 0.0f ? -1.0f : 1.0f) * max(abs(P.z), 1e-30f);
        float2 UV = P.xy / Major;
        Dx = float3((Dx.xy - UV * Dx.z) * (0.5f / Major), 0.0f);
        Dy = float3((Dy.xy - UV * Dy.z) * (0.5f / Major), 0.0f);
    }
    float3 Size = float3(View.yz, (View.w >> 4u) & 4095u);
    Dx *= Size;
    Dy *= Size;
    float Rho2 = max(dot(Dx, Dx), dot(Dy, Dy));
    float Bias = clamp(asfloat(State.y), -15.99f, 15.99f);
    float Lambda = 0.5f * log2(max(Rho2, 1e-30f)) + Bias;
    float Lod = clamp(Lambda, asfloat(State.z), asfloat(State.w));
    float Level = clamp(Lod, 0.0f, float(View.w >> 16u) - 1.0f);
    if (!(State.x & 8192u)) Level = ceil(Level - 0.5f);
    return float2(Level, Lambda);
}
float2 YukariQueryLod(float2 P, uint I, uint S)
{
    return YukariQueryLod(float3(P, 0.0f), I, S);
}
float2 YukariQueryLod(float P, uint I, uint S)
{
    return YukariQueryLod(float3(P, 0.0f, 0.0f), I, S);
}
)";

    // Apply addressing and comparison to each tap before spatial or mip
    // filtering. A sampler's border depth comes from its red component.
    constexpr char ArrayComparison[] = R"(
float YukariCompareTap(Texture2DArray<float4> Tex, int2 P, uint2 Size,
    uint Layer, uint Level, float Ref, uint Modes)
{
    uint2 Address = (Modes >> uint2(0u, 2u)) & 3u;
    uint2 Mirror = (Modes >> uint2(10u, 11u)) & 1u;
    P = ((Mirror != 0u) & (P < 0)) ? ~P : P;
    bool Border = any((Address == 3u) & (uint2(P) >= Size));
    uint2 Period = Size << (Address & 1u);
    uint2 Q = uint2(P < 0 ? ~P : P) % Period;
    Q = P < 0 ? Period - 1u - Q : Q;
    Q = Q < Size ? Q : Period - 1u - Q;
    Q = Address >= 2u ? uint2(clamp(P, 0, int2(Size) - 1)) : Q;
    float D = Border ? float(((Modes >> 6u) & 7u) >= 4u) :
        Tex.Load(int4(Q, Layer, Level)).x;
    uint Op = (Modes >> 16u) & 7u;
    return float(Op == 0u ? false : Op == 1u ? Ref < D :
        Op == 2u ? Ref == D : Op == 3u ? Ref <= D : Op == 4u ? Ref > D :
        Op == 5u ? Ref != D : Op == 6u ? Ref >= D : true);
}
float YukariCompareLevel(Texture2DArray<float4> Tex, float2 UV, int2 Offset,
    uint Layer, uint Level, float Ref, uint Modes, bool Linear)
{
    uint Width, Height, Layers, Levels;
    Tex.GetDimensions(Level, Width, Height, Layers, Levels);
    uint2 Size = uint2(Width, Height);
    float2 Texel = UV * Size - (Linear ? 0.5f : 0.0f);
    int2 P = int2(floor(Texel)) + Offset;
    float A = YukariCompareTap(Tex, P, Size, Layer, Level, Ref, Modes);
    if (!Linear) return A;
    float B = YukariCompareTap(Tex, P + int2(1, 0), Size, Layer, Level,
        Ref, Modes);
    float C = YukariCompareTap(Tex, P + int2(0, 1), Size, Layer, Level,
        Ref, Modes);
    float D = YukariCompareTap(Tex, P + 1, Size, Layer, Level, Ref, Modes);
    float2 F = frac(Texel);
    return lerp(lerp(A, B, F.x), lerp(C, D, F.x), F.y);
}
float YukariArrayShadow(Texture2DArray<float4> Tex, uint I, uint S,
    float3 P, float Ref, int2 Offset = 0)
{
    uint4 State = YukariPointStates[S];
    if (YukariPointStates[I].x & 4096u) Ref = saturate(Ref);
    float2 Query = YukariQueryLod(P.xy, I, S);
    float Lod = clamp(Query.y, asfloat(State.z), asfloat(State.w));
    bool Linear = (State.x & (Lod <= 0.0f ? 32768u : 16384u)) != 0u;
    uint Width, Height, Layers, Levels;
    Tex.GetDimensions(0u, Width, Height, Layers, Levels);
    uint Layer = uint(clamp(floor(P.z + 0.5f), 0.0f, float(Layers - 1u)));
    uint Level = uint(Query.x);
    float A = YukariCompareLevel(Tex, P.xy, Offset, Layer, Level, Ref,
        State.x, Linear);
    if (frac(Query.x) == 0.0f) return A;
    return lerp(A, YukariCompareLevel(Tex, P.xy, Offset, Layer, Level + 1u,
        Ref, State.x, Linear), frac(Query.x));
}
)";
}
