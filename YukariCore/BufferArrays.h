/*
 * PROJECT:    Yukari
 * FILE:       BufferArrays.h
 * PURPOSE:    Literal descriptor array indexing on SM4
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "YukariCore.h"
#include <spirv_hlsl.hpp>
#include <unordered_map>
#include <unordered_set>

namespace Yukari
{
    // SM4 cannot declare arrays of constant buffers. Split literal block
    // accesses before Cross emits HLSL, using the same mapping for SSBOs.
    // The original variable remains available for decorations. An unsplit
    // active array (including an indirect index) is rejected by the caller.
    class BufferArrays
    {
        struct Block
        {
            uint32_t Variable;
            uint32_t Element;
            uint32_t Id;
        };

        std::vector<Block> Blocks;
        bool m_Prepared = false;

        // HLSL gives every cbuffer array element a register. A short,
        // tightly packed array of words fits in a vector instead. Replace
        // only the member type, never the array type (other blocks may
        // share it). Direct scalar access chains retain both indices.
        static void PackPush(std::vector<uint32_t>& Words, size_t First,
            uint32_t Variable, uint32_t Pointer)
        {
            std::unordered_map<uint32_t, size_t> Types;
            std::unordered_map<uint32_t, uint32_t> Constants;
            std::unordered_set<uint32_t> Tight;
            std::unordered_map<uint32_t, uint32_t> Vectors;
            uint32_t Struct = 0;
            for (size_t I = 5; I < First; I += Words[I] >> 16)
            {
                auto C = Words.data() + I;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                auto N = C[0] >> 16;
                if (Op == spv::OpDecorate && N == 4 &&
                    C[2] == spv::DecorationArrayStride && C[3] == 4)
                {
                    Tight.insert(C[1]);
                }
                if ((Op == spv::OpTypeInt && N == 4 && C[2] == 32) ||
                    (Op == spv::OpTypeFloat && N == 3 && C[2] == 32) ||
                    (Op == spv::OpTypeArray && N == 4) ||
                    (Op == spv::OpTypeStruct && N >= 2))
                {
                    Types[C[1]] = I;
                }
                if (Op == spv::OpTypeVector && N == 4 && C[3] <= 4)
                {
                    Vectors[(C[2] << 3) | C[3]] = C[1];
                    Types[C[1]] = I;
                }
                if (Op == spv::OpConstant && N == 4)
                {
                    Constants[C[2]] = C[3];
                }
                if (Op == spv::OpTypePointer && N == 4 && C[1] == Pointer)
                {
                    Struct = C[3];
                }
            }
            if (!Struct || !Types.count(Struct) || Tight.empty())
            {
                return;
            }
            auto At = Types.at(Struct);
            auto BlockType = Words.data() + At;
            auto Length = BlockType[0] >> 16;
            if ((BlockType[0] & 0xffff) != spv::OpTypeStruct)
            {
                return;
            }
            // Reject other views and any whole-block or whole-array use.
            for (size_t I = At + Length; I < Words.size(); I += Words[I] >> 16)
            {
                auto C = Words.data() + I;
                auto Op = static_cast<spv::Op>(C[0] & 0xffff);
                auto N = C[0] >> 16;
                if (I < First)
                {
                    if (Op == spv::OpTypePointer && N == 4 &&
                        C[3] == Struct && C[1] != Pointer)
                    {
                        return;
                    }
                    continue;
                }
                if (std::find(C + 1, C + N, Variable) == C + N)
                {
                    continue;
                }
                if ((Op != spv::OpAccessChain &&
                    Op != spv::OpInBoundsAccessChain) || N < 5 ||
                    C[3] != Variable || !Constants.count(C[4]))
                {
                    return;
                }
                auto Member = Constants.at(C[4]);
                if (Member >= Length - 2 ||
                    (Tight.count(BlockType[Member + 2]) && N != 6))
                {
                    return;
                }
            }
            std::vector<uint32_t> Added;
            for (uint32_t M = 2; M < Length; ++M)
            {
                auto& Id = BlockType[M];
                if (!Tight.count(Id) || !Types.count(Id))
                {
                    continue;
                }
                auto A = Words.data() + Types.at(Id);
                if ((A[0] & 0xffff) != spv::OpTypeArray ||
                    !Types.count(A[2]) || !Constants.count(A[3]))
                {
                    continue;
                }
                auto Op = Words[Types.at(A[2])] & 0xffff;
                auto Width = Constants.at(A[3]);
                if ((Op != spv::OpTypeInt && Op != spv::OpTypeFloat) ||
                    Width < 2 || Width > 4 || Words[3] >= 0x3fffff)
                {
                    continue;
                }
                auto& Vector = Vectors[(A[2] << 3) | Width];
                if (!Vector || Types.at(Vector) > At)
                {
                    // Hoist a later definition instead of duplicating it.
                    if (Vector)
                    {
                        auto Pos = Words.data() + Types.at(Vector);
                        std::fill_n(Pos, 4, (1u << 16) | spv::OpNop);
                    }
                    else
                    {
                        Vector = Words[3]++;
                    }
                    Types[Vector] = 0;
                    Added.insert(Added.end(), { (4u << 16) | spv::OpTypeVector,
                        Vector, A[2], Width });
                }
                Id = Vector;
                Trace("SM4 packed push member=%u words=%u", M - 2, Width);
            }
            Words.insert(Words.begin() + At, Added.begin(), Added.end());
        }

    public:
        bool Split(std::vector<uint32_t>& Words, bool Pairs)
        {
            // Narrow interfaces need this mapping before any register
            // widening. Other shaders split after entry selection.
            if (this->m_Prepared)
            {
                return true;
            }
            // LowerShader has already checked instruction boundaries.
            std::unordered_map<uint32_t, uint32_t> Constants;
            std::unordered_map<uint32_t, size_t> Arrays;
            std::unordered_set<uint32_t> Combined;
            std::unordered_map<uint32_t, size_t> Pointers;
            struct Variable
            {
                size_t Array;
                uint32_t Storage;
            };
            std::unordered_map<uint32_t, Variable> Variables;
            uint32_t Push = 0;
            uint32_t PushType = 0;
            size_t First = 5;
            for (; First < Words.size(); First += Words[First] >> 16)
            {
                auto Code = Words.data() + First;
                auto Op = static_cast<spv::Op>(Code[0] & 0xffff);
                auto Length = Code[0] >> 16;
                if (Op == spv::OpFunction)
                {
                    break;
                }
                // Graphics can keep paired texture/sampler arrays native,
                // including the pixel switch for implicit gradients.
                if (!Pairs && Op == spv::OpTypeSampledImage && Length == 3)
                {
                    Combined.insert(Code[1]);
                }
                if (Op == spv::OpTypeArray && Length == 4 &&
                    !Combined.count(Code[2]))
                {
                    Arrays[Code[1]] = First;
                }
                if (Op == spv::OpTypePointer && Length == 4 &&
                    (Code[2] == spv::StorageClassUniform ||
                        Code[2] == spv::StorageClassStorageBuffer ||
                        Code[2] == spv::StorageClassUniformConstant) &&
                    Arrays.count(Code[3]))
                {
                    Pointers[Code[1]] = Arrays.at(Code[3]);
                }
                if (Op == spv::OpVariable && Length == 4 &&
                    Code[3] == spv::StorageClassPushConstant)
                {
                    Push = Push ? UINT32_MAX : Code[2];
                    PushType = Code[1];
                }
                if (Op == spv::OpVariable && Length == 4 &&
                    Pointers.count(Code[1]))
                {
                    Variables[Code[2]] = { Pointers.at(Code[1]), Code[3] };
                }
            }
            bool Pack = Push && Push != UINT32_MAX && !Arrays.empty();
            if (Variables.empty())
            {
                if (Pack)
                {
                    PackPush(Words, First, Push, PushType);
                }
                this->m_Prepared = true;
                return true;
            }
            for (size_t N = 5; N < First; N += Words[N] >> 16)
            {
                if (Words[N] == ((4u << 16) | spv::OpConstant))
                {
                    Constants[Words[N + 2]] = Words[N + 3];
                }
            }
            uint32_t Next = Words[3];
            std::vector<uint32_t> Globals;
            std::vector<uint32_t> Code;
            std::unordered_map<uint32_t, uint32_t> References;
            for (size_t N = First; N < Words.size();)
            {
                auto Op = static_cast<spv::Op>(Words[N] & 0xffff);
                auto Line = Words.data() + N;
                auto Length = Line[0] >> 16;
                N += Length;
                // Copying a descriptor pointer does not load the array.
                // The element access and its member access can be separate
                // chains, both of which must see the selected resource.
                if (Length >= 3 && (Op == spv::OpStore ||
                    Op == spv::OpCopyMemory))
                {
                    if (References.count(Line[1]))
                    {
                        Line[1] = References.at(Line[1]);
                    }
                    if (Op == spv::OpCopyMemory && References.count(Line[2]))
                    {
                        Line[2] = References.at(Line[2]);
                    }
                }
                if (Length >= 4 && (Op == spv::OpLoad ||
                    Op == spv::OpArrayLength ||
                    Op == spv::OpAccessChain || Op == spv::OpCopyObject ||
                    Op == spv::OpInBoundsAccessChain))
                {
                    auto Alias = References.find(Line[3]);
                    if (Alias != References.end())
                    {
                        Line[3] = Alias->second;
                    }
                    if (Op == spv::OpCopyObject && Variables.count(Line[3]))
                    {
                        References[Line[2]] = Line[3];
                        continue;
                    }
                }
                if ((Op != spv::OpAccessChain &&
                    Op != spv::OpInBoundsAccessChain) || Length < 5 ||
                    !Variables.count(Line[3]) || !Constants.count(Line[4]))
                {
                    Code.insert(Code.end(), Line, Line + Length);
                    continue;
                }
                auto const& Input = Variables.at(Line[3]);
                auto Array = Words.data() + Input.Array;
                auto Index = Constants.at(Line[4]);
                if (!Constants.count(Array[3]) ||
                    Index >= Constants.at(Array[3]))
                {
                    return false;
                }
                uint32_t Id = 0;
                for (auto const& Item : this->Blocks)
                {
                    if (Item.Variable == Line[3] && Item.Element == Index)
                    {
                        Id = Item.Id;
                        break;
                    }
                }
                if (!Id)
                {
                    if (Next > 0x3fffff - 2 ||
                        this->Blocks.size() >= SetCount * DescriptorSlots)
                    {
                        return false;
                    }
                    auto Storage = Input.Storage;
                    auto Pointer = Next++;
                    Id = Next++;
                    Globals.insert(Globals.end(), {
                        (4u << 16) | spv::OpTypePointer, Pointer, Storage,
                        Array[2], (4u << 16) | spv::OpVariable, Pointer, Id,
                        Storage });
                    this->Blocks.push_back({ Line[3], Index, Id });
                }
                if (Length == 5)
                {
                    // A pointer to the element itself. Use the replacement
                    // resource directly on loads; never copy an opaque value.
                    References[Line[2]] = Id;
                    continue;
                }
                Code.insert(Code.end(), { Line[0] - (1u << 16), Line[1],
                    Line[2], Id });
                Code.insert(Code.end(), Line + 5, Line + Length);
            }
            Words.resize(First);
            Words[3] = Next;
            Words.insert(Words.end(), Globals.begin(), Globals.end());
            Words.insert(Words.end(), Code.begin(), Code.end());
            if (Pack)
            {
                PackPush(Words, First + Globals.size(), Push, PushType);
            }
            this->m_Prepared = true;
            Trace("SM4 descriptor array elements=%zu", this->Blocks.size());
            return true;
        }

        // A split array keeps its original variable for decoration lookup.
        // Any residual access to that array still fails resource validation.
        bool IsSplit(uint32_t Variable) const
        {
            for (auto const& Item : this->Blocks)
            {
                if (Item.Variable == Variable)
                {
                    return true;
                }
            }
            return false;
        }

        void Decorate(spirv_cross::CompilerHLSL& Compiler) const
        {
            for (auto const& Item : this->Blocks)
            {
                // Reserve a translation-only set outside the API set range.
                Compiler.set_decoration(Item.Id, spv::DecorationDescriptorSet,
                    SetCount);
                Compiler.set_decoration(Item.Id, spv::DecorationBinding,
                    Item.Id);
                auto Index = spv::DecorationInputAttachmentIndex;
                if (Compiler.has_decoration(Item.Variable, Index))
                {
                    auto Base = Compiler.get_decoration(Item.Variable, Index);
                    Compiler.set_decoration(Item.Id, Index,
                        Base + Item.Element);
                }
                for (auto Flag : { spv::DecorationCoherent,
                    spv::DecorationVolatile, spv::DecorationRestrict,
                    spv::DecorationNonWritable, spv::DecorationNonReadable })
                {
                    if (Compiler.has_decoration(Item.Variable, Flag))
                    {
                        Compiler.set_decoration(Item.Id, Flag);
                    }
                }
            }
        }

        bool Locate(spirv_cross::CompilerHLSL const& Compiler, uint32_t Id,
            VkPipelineLayout_T const& Layout, ResourceSlot& Slot,
            spirv_cross::HLSLResourceBinding& Map) const
        {
            Map.desc_set = Compiler.get_decoration(Id,
                spv::DecorationDescriptorSet);
            Map.binding = Compiler.get_decoration(Id, spv::DecorationBinding);
            for (auto const& Item : this->Blocks)
            {
                if (Item.Id == Id)
                {
                    Slot.Element = Item.Element;
                    Id = Item.Variable;
                    break;
                }
            }
            Slot.Set = Compiler.get_decoration(Id,
                spv::DecorationDescriptorSet);
            if (Slot.Set >= SetCount)
            {
                return false;
            }
            auto const& Set = Layout.Sets[Slot.Set];
            Slot.Binding = Set.Index(Compiler.get_decoration(Id,
                spv::DecorationBinding));
            if (Slot.Binding >= Set.Count || Slot.Element >=
                Set.Bindings[Slot.Binding].descriptorCount)
            {
                return false;
            }
            auto const& Binding = Set.Bindings[Slot.Binding];
            Trace("SM4 descriptor set=%u binding=%u element=%u type=%u",
                Slot.Set, Binding.binding, Slot.Element,
                Binding.descriptorType);
            return true;
        }
    };
}
