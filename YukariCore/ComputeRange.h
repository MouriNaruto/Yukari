/*
 * PROJECT:    Yukari
 * FILE:       ComputeRange.h
 * PURPOSE:    Prove contiguous storage writes before partitioning a grid
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include <spirv_hlsl.hpp>
#include <unordered_set>
#include <vector>

namespace Yukari
{
    // Match one unconditional scalar store to a tightly packed runtime
    // array indexed by GlobalInvocationId.x. Neither a write-only binding
    // nor the invocation count alone proves the extent of a write.
    inline bool WritesGlobalX(
        spirv_cross::CompilerHLSL const& Compiler,
        spirv_cross::Resource const& Buffer,
        std::vector<uint32_t> const& Words)
    {
        auto const& Block = Compiler.get_type(Buffer.base_type_id);
        if (Block.member_types.size() != 1 ||
            Compiler.get_member_decoration(
                Block.self, 0, spv::DecorationOffset) != 0)
        {
            return false;
        }
        auto Id = Block.member_types[0];
        auto const& Element = Compiler.get_type(Id);
        if (Element.array.size() != 1 ||
            !Element.array_size_literal[0] ||
            Element.array[0] ||
            Element.width != 32 ||
            Element.vecsize != 1 ||
            Element.columns != 1 ||
            Compiler.get_decoration(Id, spv::DecorationArrayStride) != 4)
        {
            return false;
        }
        std::unordered_set<uint32_t> Zeros;
        std::unordered_set<uint32_t> Locals;
        std::unordered_set<uint32_t> Assigned;
        std::unordered_set<uint32_t> Copies;
        std::unordered_set<uint32_t> Values;
        uint32_t Component = 0;
        uint32_t Destination = 0;
        uint32_t Blocks = 0;
        bool Stored = false;
        bool Returned = false;
        for (size_t At = 5; At < Words.size();)
        {
            auto Op = Words.data() + At;
            auto Length = Op[0] >> 16;
            if (!Length || Length > Words.size() - At)
            {
                return false;
            }
            At += Length;
            switch (Op[0] & 0xffff)
            {
            case spv::OpConstant:
                if (Length == 4 && !Op[3])
                {
                    Zeros.insert(Op[2]);
                }
                break;
            case spv::OpVariable:
                if (Length == 4 && Op[3] == spv::StorageClassFunction)
                {
                    Locals.insert(Op[2]);
                }
                break;
            case spv::OpLabel:
                if (Stored)
                {
                    return false;
                }
                ++Blocks;
                break;
            case spv::OpAccessChain:
            case spv::OpInBoundsAccessChain:
                if (Length == 5 && Zeros.count(Op[4]) &&
                    Compiler.get_decoration(Op[3], spv::DecorationBuiltIn) ==
                        spv::BuiltInGlobalInvocationId)
                {
                    Component = Op[2];
                }
                else if (Length == 6 && Op[3] == Buffer.id &&
                    Zeros.count(Op[4]) && Values.count(Op[5]))
                {
                    Destination = Op[2];
                }
                break;
            case spv::OpLoad:
                if (Length >= 4 &&
                    (Op[3] == Component || Copies.count(Op[3])))
                {
                    Values.insert(Op[2]);
                }
                break;
            case spv::OpStore:
                if (Length != 3)
                {
                    return false;
                }
                if (Locals.count(Op[1]))
                {
                    // Only a single assignment in the entry block can
                    // carry X through a local across arbitrary branches.
                    if (Copies.count(Op[1]))
                    {
                        return false;
                    }
                    if (Blocks == 1 && Assigned.insert(Op[1]).second &&
                        Values.count(Op[2]))
                    {
                        Copies.insert(Op[1]);
                    }
                }
                else if (!Stored && Destination && Op[1] == Destination)
                {
                    Stored = true;
                }
                else
                {
                    return false;
                }
                break;
            case spv::OpReturn:
                if (!Stored || Returned)
                {
                    return false;
                }
                Returned = true;
                break;
            case spv::OpFunctionCall:
            case spv::OpCopyMemory:
            case spv::OpCopyMemorySized:
            case spv::OpReturnValue:
            case spv::OpUnreachable:
                return false;
            }
        }
        return Returned;
    }
}
