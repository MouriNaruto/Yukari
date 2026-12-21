/*
 * PROJECT:    Yukari
 * FILE:       ShadowOperands.h
 * PURPOSE:    Carry explicit depth comparison operands through SPIRV-Cross
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include <spirv_hlsl.hpp>
#include <unordered_map>
#include <unordered_set>

namespace Yukari
{
    // SM4/5 have no SampleCmpLevel or SampleCmpGrad. Cross emits a level
    // zero operation and omits the original LOD or derivatives. Materialize
    // those values immediately before each access in the translator's copy
    // of the module, preserving control flow and single evaluation.
    class ShadowOperands
    {
        struct Access
        {
            uint32_t Result;
            uint32_t X;
            uint32_t Y;
        };
        std::vector<Access> m_Accesses;
        bool m_Other = false;

        static bool Explicit(spv::Op Op)
        {
            return Op == spv::OpImageSampleDrefExplicitLod ||
                Op == spv::OpImageSampleProjDrefExplicitLod;
        }

    public:
        bool Capture(std::vector<uint32_t>& Words)
        {
            size_t First = 5;
            while (First < Words.size() &&
                !Explicit(spv::Op(Words[First] & 0xffff)))
            {
                First += Words[First] >> 16;
            }
            if (First >= Words.size())
            {
                return true;
            }
            std::unordered_map<uint32_t, uint32_t> Types;
            std::unordered_set<uint32_t> Images;
            std::vector<uint32_t> Code(Words.begin(), Words.begin() + 5);
            for (size_t I = 5; I < Words.size();)
            {
                auto C = Words.data() + I;
                auto Size = C[0] >> 16;
                auto Op = spv::Op(C[0] & 0xffff);
                bool Result, Typed;
                spv::HasResultAndType(Op, &Result, &Typed);
                if (Typed && Result && Size >= 3)
                {
                    Types[C[2]] = C[1];
                }
                if ((Op == spv::OpTypeImage && Size >= 9 &&
                    (C[3] == spv::Dim2D || C[3] == spv::DimCube)) ||
                    (Op == spv::OpTypeSampledImage && Size == 3 &&
                        Images.count(C[2])))
                {
                    Images.insert(C[1]);
                }
                if (Explicit(Op) && Size >= 8 && !Images.count(Types[C[3]]))
                {
                    this->m_Other = true;
                }
                else if (Explicit(Op))
                {
                    if (Size < 8 || (C[6] & ~(spv::ImageOperandsLodMask |
                        spv::ImageOperandsGradMask |
                        spv::ImageOperandsConstOffsetMask |
                        spv::ImageOperandsOffsetMask)))
                    {
                        return false;
                    }
                    bool Grad = (C[6] & spv::ImageOperandsGradMask) != 0;
                    if (Grad == bool(C[6] & spv::ImageOperandsLodMask) ||
                        (Grad && Size < 9))
                    {
                        return false;
                    }
                    Access Item = { C[2], Code[3], Grad ? Code[3] + 1 : 0 };
                    for (uint32_t N = 7; N < (Grad ? 9u : 8u); ++N)
                    {
                        auto Type = Types.find(C[N]);
                        if (Type == Types.end() || Code[3] >= 0x3fffffu)
                        {
                            return false;
                        }
                        auto Id = Code[3]++;
                        Code.insert(Code.end(), {
                            (4u << 16) | spv::OpCopyObject, Type->second,
                            Id, C[N] });
                        C[N] = Id;
                    }
                    this->m_Accesses.push_back(Item);
                }
                Code.insert(Code.end(), C, C + Size);
                I += Size;
            }
            Words.swap(Code);
            return true;
        }

        template<class Compiler>
        void Pin(Compiler& Cross) const
        {
            for (auto const& Item : this->m_Accesses)
            {
                Cross.PinShadow(Item.Result);
                Cross.PinShadow(Item.X);
                if (Item.Y)
                {
                    Cross.PinShadow(Item.Y);
                }
            }
        }

        template<class Compiler>
        bool Restore(Compiler& Cross, std::string& Source) const
        {
            for (auto const& Item : this->m_Accesses)
            {
                auto Assign = " " + Cross.InterfaceName(Item.Result) + " = ";
                auto Args = Cross.InterfaceName(Item.X) + ", ";
                if (Item.Y)
                {
                    Args += Cross.InterfaceName(Item.Y) + ", ";
                }
                size_t Start = 0;
                while ((Start = Source.find(Assign, Start)) !=
                    std::string::npos)
                {
                    auto End = Source.find(';', Start);
                    constexpr char Method[] = ".SampleCmpLevelZero(";
                    auto Call = Source.find(Method, Start);
                    Start += Assign.size();
                    if (Call >= End)
                    {
                        continue;
                    }
                    auto Comma = Source.find(',', Call);
                    if (Comma >= End)
                    {
                        return false;
                    }
                    Source.insert(Comma + 1, " " + Args);
                    Source.replace(Call, sizeof(Method) - 1, Item.Y ?
                        ".YukariCmpGrad(" : ".YukariCmpLod(");
                }
            }
            return this->m_Other || this->m_Accesses.empty() ||
                Source.find(".SampleCmpLevelZero(") == std::string::npos;
        }
    };
}
