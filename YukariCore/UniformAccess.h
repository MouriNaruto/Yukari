/*
 * PROJECT:    Yukari
 * FILE:       UniformAccess.h
 * PURPOSE:    Preserve SPIR-V offsets in nested constant buffer layouts
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "StorageAccess.h"

namespace Yukari
{
    class UniformCompiler : public spirv_cross::CompilerHLSL
    {
    private:
        struct Block
        {
            std::string Name;
            uint32_t Slot;
            uint32_t Rows;
        };

        std::vector<Block> m_Blocks;

    protected:
        bool CompileSource(std::string& Source)
        {
            Source = this->compile();
            for (auto const& Item : this->m_Blocks)
            {
                auto Slot = std::to_string(Item.Slot);
                auto const& Name = Item.Name;
                auto Decl = "RWByteAddressBuffer " + Name +
                    " : register(u" + Slot + ");";
                auto Start = Source.find(Decl);
                if (Start == std::string::npos)
                {
                    return false;
                }
                auto Read = Name + "Read";
                auto Rows = std::to_string(Item.Rows);
                auto Code = "cbuffer " + Name + "Block : register(b" + Slot +
                    ")\n{\n    uint4 " + Name + "Data[" + Rows + "];\n};\n"
                    "uint " + Read + "(uint At)\n{\n    return " + Name +
                    "Data[At >> 4u][(At >> 2u) & 3u];\n}\n";
                ReplaceAccess(Source, Name + ".Load(", Read + "(");
                for (uint32_t N = 2; N <= 4; ++N)
                {
                    auto Width = std::to_string(N);
                    if (!ReplaceAccess(Source, Name + ".Load" + Width + "(",
                        Read + Width + "("))
                    {
                        continue;
                    }
                    Code += "uint" + Width + " " + Read + Width +
                        "(uint At)\n{\n    return uint" + Width + "(" + Read +
                        "(At)";
                    for (uint32_t I = 1; I < N; ++I)
                    {
                        Code += ", " + Read + "(At + " +
                            std::to_string(I * 4) + "u)";
                    }
                    Code += ");\n}\n";
                }
                if (Source.find(Name + ".") != std::string::npos)
                {
                    return false;
                }
                Source.replace(Start, Decl.size(), Code);
                Trace("Uniform word layout b%u rows=%u", Item.Slot, Item.Rows);
            }
            return true;
        }

    public:
        using CompilerHLSL::CompilerHLSL;

        bool MapUniform(
            spirv_cross::Resource const& Resource,
            spirv_cross::HLSLResourceBinding& Map)
        {
            auto const& Type = this->get_type(Resource.base_type_id);
            if (this->buffer_is_packing_standard(Type,
                spirv_cross::BufferPackingHLSLCbufferPackOffset))
            {
                return true;
            }
            // packoffset cannot specify a nested member. Ask Cross for
            // byte offsets (including array and matrix strides), then map
            // its loads back to the original read-only b register before
            // FXC. No storage descriptor or native UAV is allocated.
            auto Size = this->get_declared_struct_size(Type);
            if (!Size || Size > 65536)
            {
                return false;
            }
            auto Name = "YukariUniform" + std::to_string(Resource.id);
            this->unset_decoration(Type.self, spv::DecorationBlock);
            this->set_decoration(Type.self, spv::DecorationBufferBlock);
            this->set_name(Resource.id, Name);
            auto Slot = Map.cbv.register_binding;
            Map.uav.register_binding = Slot;
            this->m_Blocks.push_back({ Name, Slot,
                static_cast<uint32_t>((Size + 15) / 16) });
            return true;
        }
    };
}
