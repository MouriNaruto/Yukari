/*
 * PROJECT:    Yukari
 * FILE:       ScalarMath.h
 * PURPOSE:    Exact word operations for the Shader Model 4 compiler
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "StorageAccess.h"

namespace Yukari
{
    // Bare integer literals are ambiguous between FXC's int and uint
    // overloads. Cross emits the unsigned suffix for unsigned constants.
    inline bool BitIntrinsic(std::string& Source, std::string const& From,
        std::string const& To)
    {
        if (!ReplaceAccess(Source, From, To))
        {
            return false;
        }
        size_t At = 0;
        while ((At = Source.find(To, At)) != std::string::npos)
        {
            At += To.size();
            auto End = Source.find_first_not_of("0123456789", At);
            if (End > At && End < Source.size() && Source[End] == ')')
            {
                Source.insert(End, ")");
                Source.insert(At, "int(");
            }
        }
        return true;
    }

    // HLSL firstbit operations return unsigned indices even for signed
    // operands. GLSL also needs the signed -1 sentinel in comparisons.
    inline void BitOperations(std::string& Source)
    {
        bool Low = BitIntrinsic(Source, "firstbitlow(", "YukariLow(");
        bool High = BitIntrinsic(Source, "firstbithigh(", "YukariHigh(");
        bool Count = BitIntrinsic(Source, "countbits(", "YukariCount(");
        bool Flip = BitIntrinsic(Source, "reversebits(", "YukariFlip(");
        bool NaN = ReplaceAccess(Source, "isnan(", "YukariIsNaN(") != 0;
        if (!Low && !High && !Count && !Flip && !NaN)
        {
            return;
        }
        std::string Helpers;
        for (uint32_t Width = 1; Width <= 4; ++Width)
        {
            auto Suffix = Width == 1 ? "" : std::to_string(Width);
            auto U = "uint" + Suffix;
            auto I = "int" + Suffix;
            auto Overload = [&](std::string const& Name,
                std::string const& Body, bool SignedHigh = false)
            {
                Helpers += U + " " + Name + "(" + U + " V)\n{\n" + Body +
                    "\n}\n" + I + " " + Name + "(" + I + " V)\n{\n"
                    "    return asint(" + Name + "(asuint(" +
                    (SignedHigh ? "V ^ (V >> 31)" : "V") + ")));\n}\n";
            };
            if (Low || High || Count)
            {
                Overload("YukariCount",
                    "    V -= (V >> 1u) & 0x55555555u;\n"
                    "    V = (V & 0x33333333u) + ((V >> 2u) & 0x33333333u);\n"
                    "    V = (V + (V >> 4u)) & 0x0f0f0f0fu;\n"
                    "    return (V * 0x01010101u) >> 24u;");
            }
            if (Low)
            {
                Overload("YukariLow",
                    "    return V == 0u ? 0xffffffffu : "
                    "YukariCount((V & (0u - V)) - 1u);");
            }
            if (High)
            {
                Overload("YukariHigh",
                    "    V |= V >> 1u; V |= V >> 2u; V |= V >> 4u;\n"
                    "    V |= V >> 8u; V |= V >> 16u;\n"
                    "    return YukariCount(V) - 1u;", true);
            }
            if (Flip)
            {
                Overload("YukariFlip",
                    "    V = ((V & 0x55555555u) << 1u) | "
                    "((V >> 1u) & 0x55555555u);\n"
                    "    V = ((V & 0x33333333u) << 2u) | "
                    "((V >> 2u) & 0x33333333u);\n"
                    "    V = ((V & 0x0f0f0f0fu) << 4u) | "
                    "((V >> 4u) & 0x0f0f0f0fu);\n"
                    "    V = ((V & 0x00ff00ffu) << 8u) | "
                    "((V >> 8u) & 0x00ff00ffu);\n"
                    "    return (V << 16u) | (V >> 16u);");
            }
            if (NaN)
            {
                Helpers += "bool" + Suffix + " YukariIsNaN(float" + Suffix +
                    " V)\n{\n    return (asuint(V) & 0x7fffffffu) > "
                    "0x7f800000u;\n}\n";
            }
        }
        Source.insert(0, Helpers);
        Trace("SM4 bit operations low=%u high=%u count=%u flip=%u nan=%u",
            Low ? 1u : 0u, High ? 1u : 0u, Count ? 1u : 0u,
            Flip ? 1u : 0u, NaN ? 1u : 0u);
    }

    // FXC can turn twice a two-lane dot product into dp4(I.xxyy,N.xxyy).
    // That intermediate can overflow even when dot, the projection and
    // the final result are all finite. Double only after multiplying by N.
    inline void ReflectVector(std::string& Source)
    {
        if (Source.find("reflect(") == std::string::npos)
        {
            return;
        }
        std::string Name = "YukariReflect";
        while (Source.find(Name) != std::string::npos)
        {
            Name += '_';
        }
        std::string Helpers;
        for (uint32_t Width = 1; Width <= 4; ++Width)
        {
            std::string Type = Width == 1 ? "float" :
                "float" + std::to_string(Width);
            Helpers += Type + " " + Name + "(" + Type + " I, " + Type +
                " N)\n{\n    precise float D = dot(N, I);\n    precise " +
                Type + " Projection = N * D;\n    precise " + Type +
                " R = I - Projection * 2.0f;\n    return R;\n}\n";
        }
        Source.insert(0, Helpers + "#define reflect " + Name + "\n");
        Trace("SM4 ordered reflection projection");
    }

    inline void ExtendArithmetic(std::string& Source)
    {
        ReflectVector(Source);
        BitOperations(Source);
        std::string Helpers;
        bool Product = ReplaceAccess(Source, "umulExtended(",
            "YukariMul(") != 0;
        Product |= ReplaceAccess(Source, "imulExtended(",
            "YukariSignedMul(") != 0;
        bool Add = ReplaceAccess(Source, "uaddCarry(", "YukariCarry(") != 0;
        bool Sub = ReplaceAccess(Source, "usubBorrow(", "YukariBorrow(") != 0;
        if (!Product && !Add && !Sub)
        {
            return;
        }
        for (uint32_t Width = 1; Width <= 4; ++Width)
        {
            auto Suffix = Width == 1 ? "" : std::to_string(Width);
            auto U = "uint" + Suffix;
            auto I = "int" + Suffix;
            auto Args = "(" + U + " A, " + U + " B, out " + U;
            if (Product)
            {
                // Neither cross product plus carry exceeds a single word.
                // For two's complement operands subtract the sign extension
                // contributions from the upper half modulo 2^32.
                Helpers += "void YukariMul" + Args + " Hi, out " + U +
                    " Lo)\n{\n    " + U + " X = A & 65535u, Y = B & 65535u;\n"
                    "    " + U + " H = A >> 16u, K = B >> 16u;\n"
                    "    " + U + " L = H * Y + ((X * Y) >> 16u);\n"
                    "    " + U + " R = X * K + (L & 65535u);\n"
                    "    Lo = A * B;\n"
                    "    Hi = H * K + (L >> 16u) + (R >> 16u);\n}\n"
                    "void YukariSignedMul" + Args + " Hi, out " + U +
                    " Lo)\n{\n    YukariMul(A, B, Hi, Lo);\n"
                    "    Hi -= (0u - (A >> 31u)) & B;\n"
                    "    Hi -= (0u - (B >> 31u)) & A;\n}\n"
                    "void YukariSignedMul(" + I + " A, " + I + " B, out " + I +
                    " Hi, out " + I + " Lo)\n{\n    " + U + " H, L;\n"
                    "    YukariSignedMul(asuint(A), asuint(B), H, L);\n"
                    "    Hi = asint(H); Lo = asint(L);\n}\n";
            }
            if (Add)
            {
                Helpers += U + " YukariCarry" + Args + " C)\n{\n    " + U +
                    " V = A + B; C = " + U + "(V < A); return V;\n}\n";
            }
            if (Sub)
            {
                Helpers += U + " YukariBorrow" + Args + " C)\n{\n    C = " + U +
                    "(A < B); return A - B;\n}\n";
            }
        }
        Source.insert(0, Helpers);
        Trace("SM4 extended arithmetic product=%u carry=%u borrow=%u",
            Product ? 1u : 0u, Add ? 1u : 0u, Sub ? 1u : 0u);
    }

    inline void InverseAngles(std::string& Helpers)
    {
        // Normalize the operands *before* division: the reciprocal of a
        // finite large value can flush to zero even for a normal quotient.
        // Reduce to [0, pi/8] in magnitude before evaluating the alternating
        // series. The omitted term is bounded by tan(pi/8)^19 / 19.
        Helpers += R"(
float YukariAngle(float Y, float X)
{
    uint A = asuint(Y), B = asuint(X);
    uint U = A & 0x7fffffffu, V = B & 0x7fffffffu;
    uint Large = max(U, V), Small = min(U, V);
    if (Large > 0x7f800000u) return asfloat(Large);
    int E, F;
    float M = YukariSplitFloat(asfloat(Small), E);
    float N = YukariSplitFloat(asfloat(Large), F);
    float R = YukariScaleFloat(M / (Large == 0u ? 1.0f : N), E - F);
    if (Large == 0x7f800000u) R = Small == Large ? 1.0f : 0.0f;
    bool Rotate = R > 0.41421356237f;
    float T = Rotate ? (R - 1.0f) / (R + 1.0f) : R;
    float Z = T * T;
    float P = 1.0f / 17.0f;
    P = -1.0f / 15.0f + Z * P;
    P =  1.0f / 13.0f + Z * P;
    P = -1.0f / 11.0f + Z * P;
    P =  1.0f /  9.0f + Z * P;
    P = -1.0f /  7.0f + Z * P;
    P =  1.0f /  5.0f + Z * P;
    P = -1.0f /  3.0f + Z * P;
    float Angle = T + (T * Z) * P;
    if (Rotate) Angle += 0.785398163397448f;
    if (U > V) Angle = 1.570796326794897f - Angle;
    if (B >> 31u) Angle = 3.141592653589793f - Angle;
    return asfloat(asuint(Angle) | (A & 0x80000000u));
}
float YukariArcSine(float X)
{
    float Y = sqrt(max(0.0f, (1.0f - X) * (1.0f + X)));
    return YukariAngle(X, Y);
}
)";
        for (uint32_t Width = 2; Width <= 4; ++Width)
        {
            auto F = "float" + std::to_string(Width);
            for (bool Pair : { true, false })
            {
                auto Name = Pair ? " YukariAngle" : " YukariArcSine";
                Helpers += F + Name + "(" + F + " Y" +
                    (Pair ? ", " + F + " X" : "") + ")\n{\n    " + F + " R;\n";
                for (uint32_t N = 0; N < Width; ++N)
                {
                    auto Lane = "[" + std::to_string(N) + "]";
                    Helpers += "    R" + Lane + " =" + Name + "(Y" + Lane +
                        (Pair ? ", X" + Lane : "") + ");\n";
                }
                Helpers += "    return R;\n}\n";
            }
        }
    }

    inline void ScaleBinary(std::string& Source)
    {
        bool Split = ReplaceAccess(Source, "frexp(", "YukariSplitFloat(") != 0;
        bool Join = ReplaceAccess(Source, "ldexp(", "YukariScaleFloat(") != 0;
        bool Angles = ReplaceAccess(Source, "atan2(", "YukariAngle(") != 0;
        Angles |= ReplaceAccess(Source, "asin(", "YukariArcSine(") != 0;
        if (!Split && !Join && !Angles)
        {
            return;
        }
        // HLSL frexp returns a magnitude, unlike GLSL. Work entirely in
        // binary32 bits so FTZ cannot discard a subnormal before scaling.
        std::string Helpers = R"(
float YukariSplitFloat(float X, out int Power)
{
    uint Bits = asuint(X);
    uint Field = (Bits >> 23u) & 255u;
    uint M = Bits & 0x7fffffu;
    Power = 0;
    if (Field == 255u || (Field == 0u && M == 0u)) return X;
    Power = int(Field) - 126;
    if (Field == 0u)
    {
        Power = -125;
        if (M < 0x000100u) { M <<= 16u; Power -= 16; }
        if (M < 0x010000u) { M <<= 8u; Power -= 8; }
        if (M < 0x100000u) { M <<= 4u; Power -= 4; }
        if (M < 0x400000u) { M <<= 2u; Power -= 2; }
        if (M < 0x800000u) { M <<= 1u; Power -= 1; }
    }
    return asfloat((Bits & 0x80000000u) | 0x3f000000u | (M & 0x7fffffu));
}
float YukariScaleFloat(float X, int Shift)
{
    uint Bits = asuint(X);
    uint Magnitude = Bits & 0x7fffffffu;
    if (Magnitude == 0u || Magnitude >= 0x7f800000u) return X;
    int Power;
    uint M = asuint(YukariSplitFloat(X, Power)) & 0x7fffffu;
    uint Sign = Bits & 0x80000000u;
    int Field = Power + 126 + clamp(Shift, -512, 512);
    if (Field >= 255) return asfloat(Sign | 0x7f800000u);
    if (Field > 0) return asfloat(Sign | (uint(Field) << 23u) | M);
    if (Field < -23) return asfloat(Sign);
    uint N = uint(clamp(1 - Field, 1, 24));
    M |= 0x800000u;
    uint Rounded = M + (1u << (N - 1u)) - 1u + ((M >> N) & 1u);
    return asfloat(Sign | (Rounded >> N));
}
)";
        for (uint32_t Width = 2; Width <= 4; ++Width)
        {
            auto Suffix = std::to_string(Width);
            auto F = "float" + Suffix;
            auto I = "int" + Suffix;
            for (bool Output : { true, false })
            {
                auto Name = Output ? " YukariSplitFloat" : " YukariScaleFloat";
                Helpers += F + Name + "(" + F + " X, " +
                    (Output ? "out " : "") + I + " P)\n{\n    " + F + " R;\n";
                for (uint32_t N = 0; N < Width; ++N)
                {
                    auto Lane = "[" + std::to_string(N) + "]";
                    Helpers += "    R" + Lane + " =" + Name + "(X" + Lane +
                        ", P" + Lane + ");\n";
                }
                Helpers += "    return R;\n}\n";
            }
        }
        if (Angles)
        {
            InverseAngles(Helpers);
        }
        Source.insert(0, Helpers);
        Trace("SM4 binary32 exponent decomposition angles=%u",
            Angles ? 1u : 0u);
    }
}
