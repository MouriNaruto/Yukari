/*
 * PROJECT:    Yukari
 * FILE:       Subgroups.h
 * PURPOSE:    Logical subgroup inputs and SM4 collective operations
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "PointSampling.h"
#include "ComputeStorage.h"

namespace Yukari
{
    inline bool Collective(uint32_t Op)
    {
        return Op == spv::OpGroupNonUniformElect ||
            Op == spv::OpGroupNonUniformBroadcast ||
            Op == spv::OpGroupNonUniformBroadcastFirst ||
            Op == spv::OpGroupNonUniformQuadBroadcast ||
            Op == spv::OpGroupNonUniformBallot ||
            Op == spv::OpGroupNonUniformBallotBitExtract ||
            (Op >= spv::OpGroupNonUniformIAdd &&
                Op <= spv::OpGroupNonUniformLogicalXor);
    }

    // Assign contiguous subgroups in local index order. Keep the logical
    // LocalInvocationIndex as an actual input so Cross, the independent
    // shader path and the ordered scheduler agree about its lifetime.
    inline bool SubgroupInputs(std::vector<uint32_t>& Words,
        VkPipelineShaderStageCreateInfo const& Stage, VkPipeline_T& Pipeline,
        bool& Ordered)
    {
        using namespace spv;
        using List = std::vector<uint32_t>;
        std::unordered_map<uint32_t, uint32_t> Builtins;
        std::unordered_set<uint32_t> Scopes;
        uint32_t Index = 0;
        uint32_t Candidate = 0;
        uint32_t Integer = 0;
        uint32_t LocalSize = 0;
        size_t First = 0;
        bool Count = false;
        bool Barriers = false;
        for (size_t I = 5; I < Words.size(); I += Words[I] >> 16)
        {
            auto C = Words.data() + I;
            auto Code = C[0] & 0xffff;
            auto N = C[0] >> 16;
            if (Code == OpDecorate && N == 4 && C[2] == DecorationBuiltIn)
            {
                if (C[3] == BuiltInLocalInvocationIndex)
                {
                    Index = C[1];
                }
                if (C[3] == BuiltInWorkgroupSize)
                {
                    LocalSize = C[1];
                }
                if (C[3] == BuiltInSubgroupSize ||
                    C[3] == BuiltInNumSubgroups ||
                    C[3] == BuiltInSubgroupId ||
                    C[3] == BuiltInSubgroupLocalInvocationId)
                {
                    Builtins[C[1]] = C[3];
                    Count |= C[3] == BuiltInNumSubgroups;
                    Candidate = C[1];
                }
            }
            Count |= Code == OpSpecConstantOp && N == 6 &&
                C[3] == OpCompositeExtract && LocalSize && C[4] == LocalSize;
            if (!Integer && Code == OpTypeInt && N == 4 &&
                C[2] == 32 && !C[3])
            {
                Integer = C[1];
            }
            if (Code == OpConstant && N == 4 && C[3] == ScopeSubgroup)
            {
                Scopes.insert(C[2]);
            }
            if (!First && Code == OpFunction)
            {
                First = I;
            }
            if (Code == OpControlBarrier || Code == OpMemoryBarrier)
            {
                Barriers |= N >= 3 && (Scopes.count(C[1]) ||
                    Scopes.count(C[N - 2]));
            }
            Ordered |= Collective(Code);
        }
        Ordered |= Barriers;
        if (Builtins.empty() && !Barriers)
        {
            return true;
        }
        if (!First || !Integer || Words[3] > 0x3fffff - 4)
        {
            return false;
        }
        if (Count)
        {
            spirv_cross::CompilerHLSL Original(Words);
            Original.set_entry_point(Stage.pName, ExecutionModelGLCompute);
            if (!SpecializeCompute(Original, Stage.pSpecializationInfo,
                Pipeline, false))
            {
                return false;
            }
        }
        if (!Index)
        {
            Index = Candidate;
        }
        auto Size = Pipeline.LocalSizeX * Pipeline.LocalSizeY *
            Pipeline.LocalSizeZ;
        auto Next = Words[3];
        auto Mask = Next++;
        auto Shift = Next++;
        auto ScopeId = Next++;
        List Declarations = {
            (4u << 16) | OpConstant, Integer, Mask, SubgroupWidth - 1,
            (4u << 16) | OpConstant, Integer, Shift, 5,
            (4u << 16) | OpConstant, Integer, ScopeId, ScopeWorkgroup };
        static_assert(SubgroupWidth == 32);
        List Body;
        for (size_t I = First; I < Words.size(); I += Words[I] >> 16)
        {
            auto C = Words.data() + I;
            auto Code = C[0] & 0xffff;
            auto N = C[0] >> 16;
            if (Code == OpLoad && N >= 4 && Builtins.count(C[3]))
            {
                if (N != 4 || C[1] != Integer || Next >= 0x3fffff)
                {
                    return false;
                }
                auto Kind = Builtins.at(C[3]);
                if (Kind == BuiltInSubgroupSize || Kind == BuiltInNumSubgroups)
                {
                    Declarations.insert(Declarations.end(), {
                        (4u << 16) | OpConstant, Integer, C[2],
                        Kind == BuiltInSubgroupSize ? SubgroupWidth :
                            (Size + SubgroupWidth - 1) / SubgroupWidth });
                }
                else
                {
                    bool Id = Kind == BuiltInSubgroupId;
                    Body.insert(Body.end(), {
                        (4u << 16) | OpLoad, Integer, Next, Index,
                        (5u << 16) | (Id ? OpShiftRightLogical : OpBitwiseAnd),
                        Integer, C[2], Next, Id ? Shift : Mask });
                    ++Next;
                }
                continue;
            }
            // Cross drops barriers with subgroup memory scope. Retain the
            // memory categories and force it to flush pending expressions.
            // The actual participants are the lanes at this dynamic PC.
            if (Barriers && ((Code == OpControlBarrier && N == 4) ||
                (Code == OpMemoryBarrier && N == 3)))
            {
                for (uint32_t K = 1; K < N - 1; ++K)
                {
                    if (Scopes.count(C[K]))
                    {
                        C[K] = ScopeId;
                    }
                }
            }
            Body.insert(Body.end(), C, C + N);
        }
        List Module(Words.begin(), Words.begin() + 5);
        for (size_t I = 5; I < First; I += Words[I] >> 16)
        {
            auto C = Words.data() + I;
            auto Code = C[0] & 0xffff;
            auto N = C[0] >> 16;
            if (Code == OpDecorate && N == 4 && C[1] == Index &&
                C[2] == DecorationBuiltIn)
            {
                C[3] = BuiltInLocalInvocationIndex;
            }
            // Cross's scalar constant evaluator does not extract a member
            // of the specialized WorkgroupSize vector for an array bound.
            if (Code == OpSpecConstantOp && N == 6 && LocalSize &&
                C[3] == OpCompositeExtract && C[4] == LocalSize && C[5] < 3)
            {
                uint32_t Dims[] = { Pipeline.LocalSizeX, Pipeline.LocalSizeY,
                    Pipeline.LocalSizeZ };
                Module.insert(Module.end(), { (4u << 16) | OpConstant,
                    C[1], C[2], Dims[C[5]] });
                continue;
            }
            Module.insert(Module.end(), C, C + N);
        }
        Module.insert(Module.end(), Declarations.begin(), Declarations.end());
        Module.insert(Module.end(), Body.begin(), Body.end());
        Module[3] = Next;
        Words.swap(Module);
        return true;
    }

    struct SubgroupProgram
    {
        struct Site
        {
            std::string Declaration;
            std::string Reset;
        };
        std::unordered_map<std::string, Site> Sites;
        bool Ordered = false;
        bool Parallel = false;
    };

    // Never emit native wave instructions. Each site terminates a logical
    // lane sweep. Scans capture the prefix on the appropriate side of the
    // update; a reduction reads the final value only in the next sweep.
    class SubgroupCompiler : public SampleCompiler
    {
    private:
        void emit_subgroup_op(spirv_cross::Instruction const& I) override
        {
            using namespace spv;
            using Type = spirv_cross::SPIRType;
            auto C = this->stream(I);
            auto OpCode = static_cast<Op>(I.op);
            bool Elect = OpCode == OpGroupNonUniformElect;
            bool Ballot = OpCode == OpGroupNonUniformBallot;
            bool First = OpCode == OpGroupNonUniformBroadcastFirst;
            auto Length = Elect ? 3u : (Ballot || First) ? 4u : 5u;
            if (!this->Program.Ordered || !Collective(OpCode) ||
                I.length != Length ||
                this->evaluate_constant_u32(C[2]) != ScopeSubgroup)
            {
                throw std::runtime_error("Unsupported subgroup operation");
            }
            if (OpCode == OpGroupNonUniformBallotBitExtract)
            {
                auto Bit = this->to_expression(C[4]);
                auto Bits = this->to_expression(C[3]);
                this->emit_op(C[0], C[1], "YukariMaskBit(" + Bits + ", " +
                    Bit + ")", false);
                return;
            }
            auto const& T = this->get_type(C[0]);
            bool Float = T.basetype == Type::Float;
            bool Signed = T.basetype == Type::Int;
            bool Boolean = T.basetype == Type::Boolean;
            bool Quad = OpCode == OpGroupNonUniformQuadBroadcast;
            bool Broadcast = First || Quad ||
                OpCode == OpGroupNonUniformBroadcast;
            auto Mode = Elect || Ballot || Broadcast ? 0u : C[3];
            if ((!Boolean && (T.width != 32 || (!Float && !Signed &&
                T.basetype != Type::UInt))) || T.columns != 1 ||
                !T.array.empty() || Mode > GroupOperationExclusiveScan)
            {
                throw std::runtime_error("Unsupported subgroup operand");
            }
            std::string Kind = Boolean ? "bool" : Float ? "float" :
                Signed ? "int" : "uint";
            if (T.vecsize > 1 && !Ballot)
            {
                Kind += std::to_string(T.vecsize);
            }
            auto Key = "YukariWave" + std::to_string(C[1]);
            auto Slot = Key + (Quad ? "[Vertex >> 2u]" : "[YukariWaveIndex]");
            std::string Seed = "0";
            std::string Sign;
            bool Minimum = false;
            bool Maximum = false;
            switch (OpCode)
            {
            case OpGroupNonUniformIAdd:
            case OpGroupNonUniformFAdd: Sign = "+"; break;
            case OpGroupNonUniformIMul:
            case OpGroupNonUniformFMul: Sign = "*"; Seed = "1"; break;
            case OpGroupNonUniformSMin:
            case OpGroupNonUniformUMin:
            case OpGroupNonUniformFMin: Minimum = true; break;
            case OpGroupNonUniformSMax:
            case OpGroupNonUniformUMax:
            case OpGroupNonUniformFMax: Maximum = true; break;
            case OpGroupNonUniformBitwiseAnd:
                Sign = "&";
                Seed = Signed ? "-1" : "0xffffffffu";
                break;
            case OpGroupNonUniformLogicalAnd: Sign = "&&"; Seed = "1"; break;
            case OpGroupNonUniformLogicalOr: Sign = "||"; break;
            case OpGroupNonUniformLogicalXor: Sign = "!="; break;
            case OpGroupNonUniformBitwiseOr: Sign = "|"; break;
            case OpGroupNonUniformBitwiseXor: Sign = "^"; break;
            case OpGroupNonUniformBroadcast:
            case OpGroupNonUniformBroadcastFirst:
            case OpGroupNonUniformQuadBroadcast:
            case OpGroupNonUniformElect: break;
            case OpGroupNonUniformBallot: Sign = "|"; break;
            default: throw std::runtime_error("Unknown collective");
            }
            if (Minimum)
            {
                Seed = Float ? "asfloat(0x7f800000u)" :
                    Signed ? "2147483647" : "0xffffffffu";
            }
            if (Maximum)
            {
                Seed = Float ? "asfloat(0xff800000u)" :
                    Signed ? "asint(0x80000000u)" : "0u";
            }
            auto Slots = Quad ? this->Waves * 8 : this->Waves;
            auto Dim = "[" + std::to_string(Slots) + "]";
            auto Marker = Key + "Barrier();";
            if (this->Program.Parallel)
            {
                if (Mode != GroupOperationReduce || T.vecsize != 1 ||
                    Boolean || Ballot || Elect || Broadcast)
                {
                    throw std::runtime_error("Unsupported parallel reduction");
                }
                // Snapshot every input once. This pass ends at the site;
                // only the next pass may consume its subgroup's operands.
                this->statement("YukariCheckpoint(YukariLaneId + ",
                    "YukariStride, asuint(", this->to_expression(C[4]), "));");
                this->Program.Sites[Marker] = {};
                this->statement(Marker);
                this->statement(Kind, " ", Key, " = ", Seed, ";");
                auto Value = "as" + Kind +
                    "(YukariPrior(YukariPeer + YukariStride))";
                auto Combine = Minimum || Maximum ?
                    (Minimum ? "min(" : "max(") + Key + ", " + Value + ")" :
                    Key + " " + Sign + " " + Value;
                this->statement("[loop]");
                this->statement("for (uint YukariK = 0u; YukariK < 32u; "
                    "YukariK++)");
                this->statement("{");
                this->statement("uint YukariPeer = (YukariLaneId & ~31u) "
                    "+ YukariK;");
                this->statement("YukariInvalid = YukariInvalid || "
                    "YukariPrior(YukariPeer) != YukariSaved;");
                this->statement(Key, " = ", Combine, ";");
                this->statement("}");
                this->emit_op(C[0], C[1], Key, false);
                return;
            }
            this->Program.Sites[Marker] = {
                Kind + " " + Key + Dim + " = (" + Kind + Dim + ")0;\n",
                Slot + " = (" + Kind + ")" + Seed + ";\n" };
            if (Broadcast)
            {
                if (First)
                {
                    // A sweep visits active lanes in increasing index order.
                    // Lane zero need not participate in this dynamic instance.
                    auto Seen = Key + "Seen";
                    auto& Site = this->Program.Sites.at(Marker);
                    Site.Declaration += "bool " + Seen + Dim + " = (bool" +
                        Dim + ")0;\n";
                    Seen += "[YukariWaveIndex]";
                    Site.Reset += Seen + " = false;\n";
                    this->statement(
                        Slot,
                        " = ",
                        Seen,
                        " ? ",
                        Slot,
                        " : ",
                        this->to_expression(C[3]),
                        ";");
                    this->statement(Seen, " = true;");
                }
                else
                {
                    // A uniform SPIR-V 1.5 index need not be a literal.
                    auto Lane = Quad ? "(Vertex & 3u)" : "(Vertex & 31u)";
                    this->statement(
                        Slot,
                        " = ",
                        Lane,
                        " == uint(",
                        this->to_expression(C[4]),
                        ") ? ",
                        this->to_expression(C[3]),
                        " : ",
                        Slot,
                        ";");
                }
                this->statement(Marker);
                this->emit_op(C[0], C[1], Slot, false);
                return;
            }
            if (Elect || Mode == GroupOperationExclusiveScan)
            {
                this->emit_op(C[0], C[1], Elect ? "!" + Slot : Slot, false);
            }
            std::string Expr = "true";
            if (!Elect)
            {
                auto Value = "(" + this->to_expression(C[Ballot ? 3 : 4]) +
                    ")";
                if (Ballot)
                {
                    Value = "(" + Value + " ? (1u << (Vertex & 31u)) : 0u)";
                }
                Expr = Minimum || Maximum ? (Minimum ? "min(" : "max(") +
                    Slot + ", " + Value + ")" :
                    Slot + " " + Sign + " " + Value;
            }
            this->statement(Slot, " = ", Expr, ";");
            if (Mode == GroupOperationInclusiveScan)
            {
                this->emit_op(C[0], C[1], Slot, false);
            }
            this->statement(Marker);
            if (!Elect && Mode == GroupOperationReduce)
            {
                this->emit_op(C[0], C[1], Ballot ? "uint4(" + Slot +
                    ", 0u, 0u, 0u)" : Slot, false);
            }
        }

    public:
        using SampleCompiler::SampleCompiler;
        uint32_t Waves = 0;
        SubgroupProgram Program;

        // Avoid dynamic vector addressing in a scan loop and implement
        // population count and NaN classification directly on SM4 bits.
        void Helpers(std::string& Source) const
        {
            if (Source.find("YukariMaskBit(") != std::string::npos)
            {
                Source.insert(0, R"(
bool YukariMaskBit(uint4 Mask, uint Bit)
{
    uint Word = Bit < 64u ? (Bit < 32u ? Mask.x : Mask.y) :
        (Bit < 96u ? Mask.z : Mask.w);
    return (Word & (1u << (Bit & 31u))) != 0u;
}
)");
            }
            auto Nan = ReplaceAccess(Source, "isnan(", "YukariNan(");
            auto Bits = ReplaceAccess(Source, "countbits(", "YukariBits(");
            for (std::string D : { "", "2", "3", "4" })
            {
                if (Nan)
                {
                    Source.insert(0, "bool" + D + " YukariNan(float" + D +
                        " X) { return (asuint(X) & 0x7fffffffu) > "
                        "0x7f800000u; }\n");
                }
                if (Bits)
                {
                    Source.insert(0, "uint" + D + " YukariBits(uint" + D +
                        R"( V)
{
    V -= (V >> 1u) & 0x55555555u;
    V = (V & 0x33333333u) + ((V >> 2u) & 0x33333333u);
    V = (V + (V >> 4u)) & 0x0f0f0f0fu;
    return (V * 0x01010101u) >> 24u;
}
)");
                }
            }
        }
    };
}
