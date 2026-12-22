/*
 * PROJECT:    Yukari
 * FILE:       Coverage.h
 * PURPOSE:    Per-sample masks on profiles without native coverage semantics
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include <spirv.hpp>
#include <cctype>
#include <charconv>
#include <string>
#include <unordered_map>
#include <vector>

namespace Yukari
{
    // Keep the shader's original mask computations. Each replay covers a
    // single native sample and discards fragments that excluded its bit.
    // Fragment storage writes and early tests cannot be replayed this way.
    class Coverage
    {
    private:
        uint32_t Mask = 0;
        bool m_Input = false;

    public:
        bool Input() const
        {
            return this->m_Input;
        }

        // A rectangular line is one Vulkan primitive, not two separate
        // triangle masks. Even SM5 needs their union at the shared edge.
        // Retain native coverage for early/per-sample execution and cases
        // that cannot be replayed as individual primitives.
        static bool CaptureLine(std::vector<uint32_t> const& Words)
        {
            uint32_t MaskId = 0;
            for (size_t I = 5; I < Words.size(); I += Words[I] >> 16)
            {
                auto C = Words.data() + I;
                auto Op = C[0] & 0xffff;
                auto Size = C[0] >> 16;
                if ((Op == spv::OpExecutionMode && Size >= 3 &&
                    C[2] == spv::ExecutionModeEarlyFragmentTests) ||
                    (Op == spv::OpDecorate && Size == 3 &&
                        (C[2] == spv::DecorationBufferBlock ||
                            C[2] == spv::DecorationSample)) ||
                    (Op == spv::OpMemberDecorate && Size == 4 &&
                        C[3] == spv::DecorationSample) ||
                    (Op == spv::OpVariable && Size >= 4 &&
                        C[3] == spv::StorageClassStorageBuffer))
                {
                    return false;
                }
                if (Op == spv::OpDecorate && Size == 4 &&
                    C[2] == spv::DecorationBuiltIn)
                {
                    switch (C[3])
                    {
                    case spv::BuiltInSampleMask:
                        if (MaskId)
                        {
                            return false;
                        }
                        MaskId = C[1];
                        break;
                    case spv::BuiltInSampleId:
                    case spv::BuiltInSamplePosition:
                    case spv::BuiltInPrimitiveId:
                        return false;
                    }
                }
            }
            return MaskId != 0;
        }

        bool Lower(
            std::vector<uint32_t>& Words,
            bool LowerInput,
            bool LowerOutput)
        {
            bool Early = false;
            for (size_t I = 5; I < Words.size(); I += Words[I] >> 16)
            {
                auto C = Words.data() + I;
                auto Op = C[0] & 0xffff;
                if (Op == spv::OpExecutionMode && (C[0] >> 16) >= 3 &&
                    C[2] == spv::ExecutionModeEarlyFragmentTests)
                {
                    Early = true;
                }
                if (Op == spv::OpDecorate && (C[0] >> 16) == 4 &&
                    C[2] == spv::DecorationBuiltIn &&
                    C[3] == spv::BuiltInSampleMask)
                {
                    if (this->Mask)
                    {
                        return false;
                    }
                    this->Mask = C[1];
                }
                if (Op == spv::OpVariable && (C[0] >> 16) == 4 &&
                    C[2] == this->Mask)
                {
                    this->m_Input = C[3] == spv::StorageClassInput;
                    if (!(this->m_Input ? LowerInput : LowerOutput))
                    {
                        this->Mask = 0;
                        this->m_Input = false;
                        return true;
                    }
                }
            }
            if (!this->Mask)
            {
                return true;
            }
            if (Early)
            {
                return false;
            }
            std::unordered_map<uint32_t, uint32_t> Pointees;
            std::unordered_map<uint32_t, uint32_t> Private;
            std::vector<uint32_t> Code(Words.begin(), Words.begin() + 5);
            bool Found = false;
            for (size_t I = 5; I < Words.size(); I += Words[I] >> 16)
            {
                auto C = Words.data() + I;
                auto Op = C[0] & 0xffff;
                auto Length = C[0] >> 16;
                if (Op == spv::OpDecorate && Length == 4 &&
                    C[1] == this->Mask && C[2] == spv::DecorationBuiltIn)
                {
                    continue;
                }
                if (Op == spv::OpEntryPoint && Length >= 4)
                {
                    // For SPIR-V <= 1.3 private globals are not part of
                    // the entry point interface. Skip the packed name.
                    uint32_t K = 3;
                    while (K < Length && (C[K++] >> 24))
                    {
                    }
                    auto Start = Code.size();
                    Code.insert(Code.end(), C, C + K);
                    for (; K < Length; ++K)
                    {
                        if (C[K] == this->Mask)
                        {
                            Code[Start] -= 1u << 16;
                        }
                        else
                        {
                            Code.push_back(C[K]);
                        }
                    }
                    continue;
                }
                if (Op == spv::OpTypePointer && Length == 4)
                {
                    Pointees[C[1]] = C[3];
                    if (C[2] == spv::StorageClassPrivate)
                    {
                        Private[C[3]] = C[1];
                    }
                }
                bool Root = Op == spv::OpVariable && Length == 4 &&
                    C[2] == this->Mask;
                bool Access = (Op == spv::OpAccessChain ||
                    Op == spv::OpInBoundsAccessChain) && Length == 5 &&
                    C[3] == this->Mask;
                if (Root || Access)
                {
                    if (!Pointees.count(C[1]) || Code[3] >= 0x3fffff ||
                        (Root && !this->m_Input &&
                            C[3] != spv::StorageClassOutput))
                    {
                        return false;
                    }
                    auto Type = Pointees.at(C[1]);
                    auto& Pointer = Private[Type];
                    if (!Pointer)
                    {
                        Pointer = Code[3]++;
                        auto At = Code.size();
                        if (Access)
                        {
                            At = 5;
                            while (At < Code.size() &&
                                (Code[At] & 0xffff) != spv::OpFunction)
                            {
                                At += Code[At] >> 16;
                            }
                        }
                        Code.insert(Code.begin() + At, {
                            (4u << 16) | spv::OpTypePointer, Pointer,
                            spv::StorageClassPrivate, Type });
                    }
                    C[1] = Pointer;
                    if (Root)
                    {
                        C[3] = spv::StorageClassPrivate;
                        Found = true;
                    }
                }
                Code.insert(Code.end(), C, C + Length);
            }
            Words.swap(Code);
            return Found;
        }

        uint32_t Id() const
        {
            return this->Mask;
        }

        // SM4 requires a declared sample count and a literal Load index.
        // Pass the original operands as function parameters so both are
        // evaluated once, including for a computed subpass sample index.
        static bool Loads(
            std::string& Source,
            StageMap* Planes = nullptr,
            uint32_t First = 0)
        {
            std::string Prefix = "Texture2DMS";
            size_t Start = 0;
            while ((Start = Source.find(Prefix, Start)) != std::string::npos)
            {
                auto At = Start + Prefix.size();
                bool Array = !Source.compare(At, 5, "Array");
                At += Array ? 5 : 0;
                if (At >= Source.size() || Source[At] != '<')
                {
                    Start = At;
                    continue;
                }
                auto End = Source.find('>', At);
                // Cross also emits a Texture2DMS parameter in its size
                // query helper. Match the declaration's sample count; this
                // is a parameter, not a second registered resource.
                constexpr char Query[] = "spvTextureSize(";
                constexpr auto Length = sizeof(Query) - 1;
                if (End != std::string::npos && Start >= Length &&
                    !Source.compare(Start - Length, Length, Query))
                {
                    if (Source.find(',', At) > End)
                    {
                        Source.insert(End, ", 4");
                    }
                    Start = End + 1;
                    continue;
                }
                constexpr char Register[] = " : register(t";
                auto Reg = Source.find(Register, End);
                auto Close = Source.find(';', End);
                if (End == std::string::npos || Reg >= Close ||
                    Close == std::string::npos || End + 2 >= Reg)
                {
                    return false;
                }
                auto Name = Source.substr(End + 2, Reg - End - 2);
                auto Type = Source.substr(At + 1, End - At - 1);
                if (Type.find(',') != std::string::npos)
                {
                    Start = Close + 1;
                    continue;
                }
                auto Load = Name + ".Load(";
                auto Call = "YukariReadMS_" + Name + "(";
                bool Read = false;
                size_t Use = Close + 1;
                while ((Use = Source.find(Load, Use)) != std::string::npos)
                {
                    if (Use && (Source[Use - 1] == '_' ||
                        ::isalnum(static_cast<unsigned char>(Source[Use - 1]))))
                    {
                        ++Use;
                        continue;
                    }
                    Source.replace(Use, Load.size(), Call);
                    Use += Call.size();
                    Read = true;
                }
                if (!Read)
                {
                    Source.insert(End, ", 4");
                    Start = Close + 4;
                    continue;
                }
                auto Helper = "\n" + Type + " " + Call +
                    (Array ? "int3" : "int2") + " P, int I)\n{\n";
                if (Planes)
                {
                    // VS/GS/CS 4.0 cannot issue ld_ms. The physical array
                    // contains four slices per logical layer. Size queries
                    // have already been mapped to the original view.
                    auto Begin = Source.data() + Reg + sizeof(Register) - 1;
                    uint32_t Slot = 0;
                    auto Result = std::from_chars(Begin,
                        Source.data() + Close, Slot);
                    if (Result.ec != std::errc() || *Result.ptr != ')' ||
                        Slot < First || Slot - First >= SamplerSlots)
                    {
                        return false;
                    }
                    Planes->SamplePlanes |= uint64_t(1) << (Slot - First);
                    Helper += "    return uint(I) < 4u ? " + Load +
                        (Array ? "int4(P.xy, P.z * 4 + I, 0)" :
                            "int4(P, I, 0)") + ") : (" + Type + ")0;\n}\n";
                    Source.insert(Close + 1, Helper);
                    constexpr char Texture[] = "Texture2DArray";
                    Source.replace(Start, At - Start, Texture);
                    Start = Close + 1 + Helper.size() + sizeof(Texture) - 1 -
                        (At - Start);
                    continue;
                }
                Helper += "    return ";
                for (int I = 0; I < 4; ++I)
                {
                    auto Id = std::to_string(I);
                    Helper += "I == " + Id + " ? " + Load +
                        "P, " + Id + ") :\n        ";
                }
                Helper += "(" + Type + ")0;\n}\n";
                Source.insert(Close + 1, Helper);
                Source.insert(End, ", 4");
                Start = Close + Helper.size() + 4;
            }
            return true;
        }

        // The output merger selects exactly one sample during each replay.
        // Feed its index to subpassLoad instead of requiring SV_SampleIndex
        // (PS 4.1). This does not enable general per-sample interpolation.
        static bool Index(std::string& Source, bool& Replay)
        {
            std::string Semantic = " : SV_SampleIndex;";
            auto At = Source.find(Semantic);
            if (At == std::string::npos)
            {
                return true;
            }
            auto Start = Source.rfind('\n', At) + 1;
            auto First = Source.rfind(' ', At - 1) + 1;
            if (First <= Start || First >= At)
            {
                return false;
            }
            auto Field = "stage_input." + Source.substr(First, At - First);
            Source.erase(Start, At + Semantic.size() - Start);
            auto Use = Source.find(Field);
            if (Use == std::string::npos)
            {
                return false;
            }
            Source.replace(Use, Field.size(), "(YukariBit == 1u ? 0u : "
                "YukariBit == 2u ? 1u : YukariBit == 4u ? 2u : 3u)");
            if (!Replay)
            {
                Source.insert(0, "cbuffer YukariMask : register(b12) "
                    "{ uint YukariBit; };\n");
            }
            Replay = true;
            Trace("SM4 sample index replay");
            return true;
        }

        // When a native input cannot describe the current primitive, fetch
        // its rasterized mask before calling the fragment function.
        // Use the unmodified position from the signature, not a user value.
        bool Read(std::string& Source, VkSampleCountFlagBits Samples) const
        {
            auto At = Source.rfind(" main(");
            auto End = Source.find(')', At);
            auto Call = Source.rfind("\n    frag_main();");
            if (End >= Call || Call == std::string::npos ||
                Source.find("YukariCoverage[1]") == std::string::npos ||
                Source.find("YukariRasterMask") != std::string::npos)
            {
                return false;
            }
            std::string Position = "YukariRasterMaskPosition";
            auto Field = Source.find(" : SV_Position;");
            if (Field < At)
            {
                auto Name = Source.rfind(' ', Field - 1) + 1;
                Position = "stage_input." + Source.substr(Name, Field - Name);
            }
            else
            {
                std::string Parameter = End == At + 6 ? "" : ", ";
                Parameter += "float4 " + Position + " : SV_Position";
                Source.insert(End, Parameter);
                Call += Parameter.size();
            }
            bool Multi = Samples == VK_SAMPLE_COUNT_4_BIT;
            std::string Texture = Multi ? "Texture2DMS<float4, 4>" :
                "Texture2D<float4>";
            std::string Expression = "\n    YukariCoverage[0] = ";
            auto Count = static_cast<uint32_t>(Samples);
            for (uint32_t I = 0; I < Count; ++I)
            {
                auto Lane = std::to_string(I);
                auto Coord = Multi ? "int2(" + Position + ".xy), " + Lane :
                    "int3(" + Position + ".xy, 0)";
                if (I)
                {
                    Expression += " | ";
                }
                Expression += "(int(YukariRasterMask.Load(" + Coord +
                    ").x) << " + Lane + ")";
            }
            Source.insert(Call, Expression + ";");
            Source.insert(0, Texture + " YukariRasterMask : register(t" +
                std::to_string(CoverageSlot) + ");\n");
            return true;
        }

        bool Apply(std::string& Source) const
        {
            std::string Call = "\n    frag_main();";
            auto At = Source.rfind(Call);
            if (At == std::string::npos ||
                Source.find("YukariCoverage[1]") == std::string::npos)
            {
                return false;
            }
            Source.insert(At + Call.size(),
                "\n    if ((uint(YukariCoverage[0]) & YukariBit) == 0u)"
                " discard;");
            Source.insert(0, "cbuffer YukariMask : register(b12) "
                "{ uint YukariBit; };\n");
            return true;
        }
    };
}
