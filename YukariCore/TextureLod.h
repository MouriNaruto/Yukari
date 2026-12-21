/*
 * PROJECT:    Yukari
 * FILE:       TextureLod.h
 * PURPOSE:    LOD queries and depth comparisons with explicit footprints
 *
 * LICENSE:    The MIT License
 */

#pragma once

namespace Yukari
{
    // Evaluate derivatives before face selection. For a cube the sign and
    // orientation of the two projected axes do not affect their norm.
    constexpr char TextureLod[] = R"(
float2 YukariLevels(float Base, uint I, uint S)
{
    uint4 State = YukariPointStates[S];
    float Bias = clamp(asfloat(State.y), -15.99f, 15.99f);
    float Lambda = Base + Bias;
    float Lod = clamp(Lambda, asfloat(State.z), asfloat(State.w));
    float Last = float(YukariPointStates[I].w >> 16u) - 1.0f;
    float Level = clamp(Lod, 0.0f, Last);
    if (!(State.x & 8192u)) Level = ceil(Level - 0.5f);
    return float2(Level, Lambda);
}
float2 YukariGradient(float3 P, float3 Dx, float3 Dy, uint I, uint S)
{
    uint4 View = YukariPointStates[I];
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
    return YukariLevels(0.5f * log2(max(Rho2, 1e-30f)), I, S);
}
float2 YukariQueryLod(float3 P, uint I, uint S)
{
    return YukariGradient(P, ddx(P), ddy(P), I, S);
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

    constexpr char CubeProjection[] = R"(
float3 YukariProjectFace(float3 P, float Base)
{
    float3 A = abs(P);
    float Major = max(max(A.x, A.y), A.z);
    float3 Q = P / max(Major, 1e-30f);
    float3 V = A.z == Major ? (P.z < 0.0f ? float3(-Q.x, -Q.y, 5) :
        float3(Q.x, -Q.y, 4)) : A.y == Major ?
        (P.y < 0.0f ? float3(Q.x, -Q.z, 3) : float3(Q.x, Q.z, 2)) :
        (P.x < 0.0f ? float3(Q.z, -Q.y, 1) : float3(-Q.z, -Q.y, 0));
    return float3(V.xy * 0.5f + 0.5f, V.z + Base);
}
// Reproject the centre of a filter tap falling off the selected face.
int3 YukariAcrossFace(int2 P, int Size, uint Layer)
{
    float2 T = (float2(P) + 0.5f) * (2.0f / Size) - 1.0f;
    uint F = Layer % 6u;
    float S = (F & 1u) ? -1.0f : 1.0f;
    float3 V = F < 2u ? float3(S, -T.y, -S * T.x) :
        F < 4u ? float3(T.x, S, S * T.y) : float3(S * T.x, -T.y, S);
    float3 Q = YukariProjectFace(V, float(Layer - F));
    return int3(clamp(floor(Q.xy * Size), 0.0f, float(Size - 1)), Q.z);
}
)";

    // Apply addressing and comparison to each tap before spatial or mip
    // filtering. A sampler's border depth comes from its red component.
    constexpr char DepthComparison[] = R"(
float YukariCompareValue(YKTexture Tex, int2 P, uint2 Size,
    uint Layer, uint Level, float Ref, uint Modes)
{
#ifdef YKCube
    if ((Modes & 524288u) && any(uint2(P) >= Size))
    {
        int3 Face = YukariAcrossFace(P, int(Size.x), Layer);
        P = Face.xy;
        Layer = uint(Face.z);
    }
#endif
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
        Tex.Load(YKLocation(Q, Layer, Level)).x;
    uint Op = (Modes >> 16u) & 7u;
    return float(Op == 0u ? false : Op == 1u ? Ref < D :
        Op == 2u ? Ref == D : Op == 3u ? Ref <= D : Op == 4u ? Ref > D :
        Op == 5u ? Ref != D : Op == 6u ? Ref >= D : true);
}
float YukariCompareTap(YKTexture Tex, int2 P, uint2 Size,
    uint Layer, uint Level, float Ref, uint Modes)
{
    float Value = YukariCompareValue(Tex, P, Size, Layer, Level, Ref, Modes);
#ifdef YKCube
    // At a corner average the three adjacent face texels after comparing.
    if ((Modes & 524288u) && all(uint2(P) >= Size))
    {
        int2 Q = clamp(P, 0, int2(Size) - 1);
        float A = YukariCompareValue(Tex, Q, Size, Layer, Level, Ref, Modes);
        float B = YukariCompareValue(Tex, int2(Q.x, P.y), Size, Layer, Level,
            Ref, Modes);
        float C = YukariCompareValue(Tex, int2(P.x, Q.y), Size, Layer, Level,
            Ref, Modes);
        Value = (A + B + C) / 3.0f;
    }
#endif
    return Value;
}
float YukariCompareLevel(YKTexture Tex, float2 UV, int2 Offset, uint2 Base,
    uint Layer, uint Level, float Ref, uint Modes, bool Linear)
{
    uint2 Size = max(Base >> Level, 1u);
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
float YukariShadowFilter(YKTexture Tex, uint I, uint S, YKCoord P,
    float Ref, int2 Offset, float2 Query)
{
    uint4 State = YukariPointStates[S];
    uint4 View = YukariPointStates[I];
    if (View.x & 4096u) Ref = saturate(Ref);
    float Lod = clamp(Query.y, asfloat(State.z), asfloat(State.w));
    bool Linear = (State.x & (Lod <= 0.0f ? 32768u : 16384u)) != 0u;
    uint Layer = YKLayer(P);
#ifdef YKCube
    if (View.w & 8u)
        State.x = (State.x & (7u << 16u)) | 10u | (Linear ? 524288u : 0u);
#endif
    uint Level = uint(Query.x);
    float A = YukariCompareLevel(Tex, P.xy, Offset, View.yz, Layer, Level,
        Ref, State.x, Linear);
    if (frac(Query.x) == 0.0f) return A;
    return lerp(A, YukariCompareLevel(Tex, P.xy, Offset, View.yz, Layer,
        Level + 1u, Ref, State.x, Linear), frac(Query.x));
}
float YukariCmpLod(YKTexture Tex, uint I, uint S, float Lod, YKCoord P,
    float Ref, int2 Offset = 0)
{
    return YukariShadowFilter(Tex, I, S, P, Ref, Offset,
        YukariLevels(Lod, I, S));
}
float YukariCmpGrad(YKTexture Tex, uint I, uint S, float2 Dx, float2 Dy,
    YKCoord P, float Ref, int2 Offset = 0)
{
    float2 Q = YukariGradient(float3(P.xy, 0), float3(Dx, 0),
        float3(Dy, 0), I, S);
    return YukariShadowFilter(Tex, I, S, P, Ref, Offset, Q);
}
float YukariArrayShadow(YKTexture Tex, uint I, uint S, YKCoord P,
    float Ref, int2 Offset = 0)
{
    return YukariShadowFilter(Tex, I, S, P, Ref, Offset,
        YukariQueryLod(P.xy, I, S));
}
#undef YKTexture
#undef YKCoord
#undef YKLocation
#undef YKLayer
)";

    constexpr char PlaneComparison[] = R"(
#define YKTexture Texture2D<float4>
#define YKCoord float2
#define YKLocation(P, L, M) int3(P, M)
#define YKLayer(P) 0u
)";

    constexpr char ArrayComparison[] = R"(
#define YKTexture Texture2DArray<float4>
#define YKCoord float3
#define YKLocation(P, L, M) int4(P, L, M)
#define YKLayer(P) uint(clamp(floor(P.z + 0.5f), 0.0f, \
    float((View.w >> 4u) & 4095u) - 1.0f))
)";

    constexpr char CubeComparison[] = R"(
#undef YKCube
float3 YukariFaceCoords(float3 V, uint I)
{
    return YukariProjectFace(V, 0.0f);
}
float3 YukariFaceCoords(float4 V, uint I)
{
    uint Faces = (YukariPointStates[I].w >> 4u) & 4095u;
    float Cube = clamp(floor(V.w + 0.5f), 0.0f, float(Faces / 6u) - 1.0f);
    return YukariProjectFace(V.xyz, 6.0f * Cube);
}
#define YKCompareCube(T) \
float YukariFaceLod(Texture2DArray<float4> Tex, uint I, uint S, float Lod, \
    T P, float Ref) \
{ \
    return YukariShadowFilter(Tex, I, S, YukariFaceCoords(P, I), Ref, 0, \
        YukariLevels(Lod, I, S)); \
} \
float YukariFaceGrad(Texture2DArray<float4> Tex, uint I, uint S, float3 Dx, \
    float3 Dy, T P, float Ref) \
{ \
    return YukariShadowFilter(Tex, I, S, YukariFaceCoords(P, I), Ref, 0, \
        YukariGradient(P.xyz, Dx, Dy, I, S)); \
} \
float YukariFaceShadow(Texture2DArray<float4> Tex, uint I, uint S, T P, \
    float Ref) \
{ \
    return YukariShadowFilter(Tex, I, S, YukariFaceCoords(P, I), Ref, 0, \
        YukariQueryLod(P.xyz, I, S)); \
}
YKCompareCube(float3)
YKCompareCube(float4)
#undef YKCompareCube
)";
}
