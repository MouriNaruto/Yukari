/*
 * PROJECT:    Yukari
 * FILE:       GraphicsReads.h
 * PURPOSE:    Fetch read-only graphics storage descriptors with SM4 SRVs
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "StorageAccess.h"
#include <unordered_map>

namespace Yukari
{
    // SM4 has typed texture loads in both graphics stages but no graphics
    // UAVs. Rewrite integer-coordinate reads to fetches at view level zero.
    // Keep the original image format for checking the bound storage view.
    class GraphicsReads
    {
    private:
        struct Image
        {
            spv::ImageFormat Format;
            bool Buffer;
        };
        std::unordered_map<uint32_t, Image> Images;

    public:
        bool Storage(uint32_t Type) const
        {
            return this->Images.count(Type) != 0;
        }

        spv::ImageFormat Format(uint32_t Type) const
        {
            return this->Images.at(Type).Format;
        }

        bool Lower(std::vector<uint32_t>& Words)
        {
            uint32_t Integer = 0;
            for (size_t N = 5; N < Words.size(); N += Words[N] >> 16)
            {
                auto C = Words.data() + N;
                auto Length = C[0] >> 16;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                if (Op == spv::OpTypeInt && Length == 4 && C[2] == 32)
                {
                    Integer = C[1];
                }
                if (Op == spv::OpTypeImage && Length >= 9 && C[7] == 2 &&
                    C[3] != spv::DimSubpassData)
                {
                    if (C[6] || C[3] == spv::DimCube || C[3] == spv::DimRect)
                    {
                        return false;
                    }
                    this->Images[C[1]] = { static_cast<spv::ImageFormat>(C[8]),
                        C[3] == spv::DimBuffer };
                }
                if (Op == spv::OpImageWrite)
                {
                    // Keep the typed UAV intact for fragment store lowering.
                    // The resource and the store site are checked separately.
                    this->Images.clear();
                    return Length == 4;
                }
            }
            if (this->Images.empty())
            {
                return true;
            }
            if (Words[3] >= 0x3ffffd)
            {
                return false;
            }
            std::unordered_map<uint32_t, Image> Objects;
            std::vector<uint32_t> Code(Words.begin(), Words.begin() + 5);
            uint32_t Zero = 0;
            for (size_t N = 5; N < Words.size(); N += Words[N] >> 16)
            {
                auto C = Words.data() + N;
                auto Length = C[0] >> 16;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                if (Op == spv::OpTypeImage && Length >= 9 &&
                    this->Storage(C[1]))
                {
                    C[7] = 1;
                    C[8] = spv::ImageFormatUnknown;
                }
                if (Op == spv::OpFunction && !Zero)
                {
                    if (!Integer)
                    {
                        Integer = Code[3]++;
                        Code.insert(Code.end(), { (4u << 16) | spv::OpTypeInt,
                            Integer, 32, 0 });
                    }
                    Zero = Code[3]++;
                    Code.insert(Code.end(), { (4u << 16) | spv::OpConstant,
                        Integer, Zero, 0 });
                }
                if (Op == spv::OpImageWrite || Op == spv::OpImageTexelPointer)
                {
                    return false;
                }
                if (Length >= 3 && (Op == spv::OpLoad ||
                    Op == spv::OpCopyObject || Op == spv::OpFunctionParameter)
                    && this->Storage(C[1]))
                {
                    Objects.emplace(C[2], this->Images.at(C[1]));
                }
                if (Op == spv::OpImageRead)
                {
                    if (Length != 5 || !Objects.count(C[3]))
                    {
                        return false;
                    }
                    bool Buffer = Objects.at(C[3]).Buffer;
                    Code.insert(Code.end(), { ((Buffer ? 5u : 7u) << 16) |
                        spv::OpImageFetch, C[1], C[2], C[3], C[4] });
                    if (!Buffer)
                    {
                        Code.insert(Code.end(), { spv::ImageOperandsLodMask,
                            Zero });
                    }
                }
                else if (Op == spv::OpImageQuerySize && Length == 4 &&
                    Objects.count(C[3]) && !Objects.at(C[3]).Buffer)
                {
                    Code.insert(Code.end(), { (5u << 16) |
                        spv::OpImageQuerySizeLod, C[1], C[2], C[3], Zero });
                }
                else
                {
                    Code.insert(Code.end(), C, C + Length);
                }
            }
            Words.swap(Code);
            return true;
        }
    };
}
