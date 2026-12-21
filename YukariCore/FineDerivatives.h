/*
 * PROJECT:    Yukari
 * FILE:       FineDerivatives.h
 * PURPOSE:    Evaluate adjacent fragment expressions on shader model 4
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
    // SM4 can take one difference for an entire quad. That is sufficient
    // for an affine plane, not for a perspective varying, product or sample.
    // Reconstruct the adjacent lane's interpolants from affine planes, then
    // replay only the side-effect-free expression feeding the derivative.
    class FineDerivatives
    {
    private:
        using Words = std::vector<uint32_t>;
        using Line = uint32_t const*;
        Words const& m_Source;
        Words m_Code;
        std::unordered_map<uint32_t, Line> m_Definitions;
        std::unordered_map<uint32_t, std::vector<Line>> m_Stores;
        std::unordered_set<uint32_t> m_Indirect;
        std::unordered_set<uint32_t> m_Linear;
        std::unordered_set<uint32_t> m_Flat;
        std::unordered_set<uint32_t> m_Unsupported;
        std::unordered_map<uint32_t, uint32_t> m_Peers;
        uint32_t m_Next;
        uint32_t m_Position = 0;
        uint32_t m_Vector = 0;
        uint32_t m_Float = 0;
        uint32_t m_Unsigned = 0;
        uint32_t m_One = 0;
        uint32_t m_Bit = 0;
        uint32_t m_Step = 0;
        uint32_t m_Weight = 0;
        uint32_t m_Inverse = 0;
        spv::Op m_Slope = spv::OpNop;

        Line Definition(uint32_t Id) const
        {
            auto It = this->m_Definitions.find(Id);
            return It == this->m_Definitions.end() ? nullptr : It->second;
        }

        uint32_t Emit(spv::Op Op, uint32_t Type,
            std::initializer_list<uint32_t> Args)
        {
            auto Id = this->m_Next++;
            auto Size = static_cast<uint32_t>(Args.size()) + 3;
            this->m_Code.insert(this->m_Code.end(), {
                (Size << 16) | Op, Type, Id });
            this->m_Code.insert(this->m_Code.end(), Args);
            return Id;
        }

        spv::Op Multiply(uint32_t Type) const
        {
            return Type == this->m_Float ? spv::OpFMul :
                spv::OpVectorTimesScalar;
        }

        uint32_t Adjacent(uint32_t Type, uint32_t Value)
        {
            auto Delta = this->Emit(this->m_Slope, Type, { Value });
            auto Offset = this->Emit(this->Multiply(Type), Type,
                { Delta, this->m_Step });
            return this->Emit(spv::OpFAdd, Type, { Value, Offset });
        }

        // A canonical induction variable is the same for all fragments
        // reaching a derivative in uniform control flow. Require a constant
        // preheader assignment and a single constant step on the back edge.
        bool Induction(Line First, Line Last, Line Load) const
        {
            auto Start = this->Definition(First[2]);
            auto Add = this->Definition(Last[2]);
            auto End = this->m_Source.data() + this->m_Source.size();
            if (!Start || *Start != ((4u << 16) | spv::OpConstant) ||
                !Add || *Add != ((5u << 16) | spv::OpIAdd) ||
                First + 3 >= Load || Last <= Load || Last - First < 22 ||
                End - Last < 5 || Add != Last - 5)
            {
                return false;
            }
            auto Step = this->Definition(Add[4]);
            auto Header = First + 5;
            auto Back = Last - 11;
            return Step && *Step == ((4u << 16) | spv::OpConstant) &&
                First[3] == ((2u << 16) | spv::OpBranch) &&
                *Header == ((2u << 16) | spv::OpLabel) &&
                Header[1] == First[4] &&
                Header[2] == ((4u << 16) | spv::OpLoopMerge) &&
                *Back == ((2u << 16) | spv::OpLabel) &&
                Back[1] == Header[4] &&
                Back[2] == ((4u << 16) | spv::OpLoad) &&
                Back[4] == Add[3] && Back[5] == First[1] &&
                Last[3] == ((2u << 16) | spv::OpBranch) &&
                Last[4] == Header[1];
        }

        uint32_t LoadPeer(Line Load, uint32_t Depth)
        {
            auto Id = Load[3];
            auto Root = this->Definition(Id);
            uint32_t Channel = 0;
            if (Root && (*Root == ((5u << 16) | spv::OpAccessChain) ||
                *Root == ((5u << 16) | spv::OpInBoundsAccessChain)))
            {
                auto Index = this->Definition(Root[4]);
                if (!Index || *Index != ((4u << 16) | spv::OpConstant))
                {
                    return 0;
                }
                Channel = Index[3];
                Id = Root[3];
                Root = this->Definition(Id);
            }
            if (!Root || *Root != ((4u << 16) | spv::OpVariable) ||
                this->m_Unsupported.count(Id))
            {
                return 0;
            }
            if (Root[3] == spv::StorageClassUniformConstant ||
                (Root[3] == spv::StorageClassUniform &&
                    !this->m_Unsupported.count(Root[1])) ||
                this->m_Flat.count(Id))
            {
                return Load[2];
            }
            if (Id != Load[3])
            {
                auto Pointer = this->Definition(Root[1]);
                auto Vector = Pointer && *Pointer ==
                    ((4u << 16) | spv::OpTypePointer) ?
                    this->Definition(Pointer[3]) : nullptr;
                if (!Vector || *Vector != ((4u << 16) | spv::OpTypeVector) ||
                    Channel >= Vector[3])
                {
                    return 0;
                }
            }
            if (Root[3] == spv::StorageClassFunction &&
                !this->m_Indirect.count(Id))
            {
                auto const& Writes = this->m_Stores[Id];
                if (Writes.size() == 1 && Writes.front() < Load)
                {
                    // Do not move a conditional definition past its merge.
                    for (auto I = Writes.front() + 3; I < Load; I += *I >> 16)
                    {
                        if ((*I & 0xffff) == spv::OpLabel)
                        {
                            return 0;
                        }
                    }
                    auto V = this->Peer(Writes.front()[2], Depth + 1);
                    return !V || Id == Load[3] ? V : this->Emit(
                        spv::OpCompositeExtract, Load[1], { V, Channel });
                }
                return Id == Load[3] && Writes.size() == 2 &&
                    this->Induction(Writes[0], Writes[1], Load) ? Load[2] : 0;
            }
            if (Root[3] != spv::StorageClassInput)
            {
                return 0;
            }
            auto Type = Load[1];
            auto Shape = this->Definition(Type);
            if (Type != this->m_Float && (!Shape ||
                *Shape != ((4u << 16) | spv::OpTypeVector) ||
                Shape[2] != this->m_Float))
            {
                return 0;
            }
            if (this->m_Linear.count(Id))
            {
                return this->Adjacent(Type, Load[2]);
            }
            // gl_FragCoord.w is reciprocal clip W. Both it and the product
            // of a perspective interpolant with it are screen-linear.
            auto Plane = this->Emit(this->Multiply(Type), Type,
                { Load[2], this->m_Weight });
            auto Peer = this->Adjacent(Type, Plane);
            return this->Emit(this->Multiply(Type), Type,
                { Peer, this->m_Inverse });
        }

        uint32_t Peer(uint32_t Id, uint32_t Depth)
        {
            auto C = this->Definition(Id);
            if (!C || Depth > 64 || this->m_Next >= 0x3fffff - 16 ||
                this->m_Code.size() > this->m_Source.size() + (1u << 18))
            {
                return 0;
            }
            auto Known = this->m_Peers.find(Id);
            if (Known != this->m_Peers.end())
            {
                return Known->second;
            }
            auto Op = static_cast<spv::Op>(C[0] & 0xffff);
            auto Length = C[0] >> 16;
            if (Op >= spv::OpConstantTrue && Op <= spv::OpSpecConstantOp)
            {
                return Id;
            }
            if (Op == spv::OpLoad && Length == 4)
            {
                auto Value = this->LoadPeer(C, Depth);
                this->m_Peers.emplace(Id, Value);
                return Value;
            }
            // Only clone pure operations. Literal shuffle and component
            // indices are not IDs. Keep the original implicit gradients
            // when fetching the texture at the adjacent coordinates.
            bool Sample = Op == spv::OpImageSampleImplicitLod && Length == 5;
            uint32_t End = Length;
            if (Op == spv::OpVectorShuffle && Length >= 6)
            {
                End = 5;
            }
            else if (Op == spv::OpCompositeExtract && Length >= 5)
            {
                End = 4;
            }
            else if (!Sample && Op != spv::OpCompositeConstruct &&
                Op != spv::OpCopyObject && Op != spv::OpSampledImage &&
                !(Op >= spv::OpConvertFToU && Op <= spv::OpFConvert) &&
                !(Op >= spv::OpSNegate && Op <= spv::OpDot))
            {
                return 0;
            }
            Words Copy(C, C + Length);
            for (uint32_t N = 3; N < End; ++N)
            {
                Copy[N] = this->Peer(C[N], Depth + 1);
                if (!Copy[N])
                {
                    return 0;
                }
            }
            if (Sample)
            {
                auto Coord = this->Definition(C[4]);
                auto Image = this->Definition(C[3]);
                auto Pair = this->Definition(Image[1]);
                auto Type = Pair && *Pair ==
                    ((3u << 16) | spv::OpTypeSampledImage) ?
                    this->Definition(Pair[2]) : nullptr;
                if (!Type || (*Type >> 16) < 9 ||
                    (*Type & 0xffff) != spv::OpTypeImage ||
                    Type[5] || Type[6] || Type[3] > spv::Dim3D)
                {
                    return 0;
                }
                auto X = this->Emit(spv::OpDPdx, Coord[1], { C[4] });
                auto Y = this->Emit(spv::OpDPdy, Coord[1], { C[4] });
                Copy[0] = (8u << 16) | spv::OpImageSampleExplicitLod;
                Copy.insert(Copy.end(), { spv::ImageOperandsGradMask, X, Y });
            }
            Copy[2] = this->m_Next++;
            this->m_Code.insert(this->m_Code.end(), Copy.begin(), Copy.end());
            this->m_Peers.emplace(Id, Copy[2]);
            return Copy[2];
        }

        bool Difference(Line C)
        {
            bool X = (C[0] & 0xffff) == spv::OpDPdxFine;
            this->m_Slope = X ? spv::OpDPdx : spv::OpDPdy;
            this->m_Peers.clear();
            auto F = this->m_Float;
            auto U = this->m_Unsigned;
            auto P = this->Emit(spv::OpLoad, this->m_Vector,
                { this->m_Position });
            auto Axis = this->Emit(spv::OpCompositeExtract, F,
                { P, X ? 0u : 1u });
            auto Pixel = this->Emit(spv::OpConvertFToU, U, { Axis });
            auto Odd = this->Emit(spv::OpBitwiseAnd, U,
                { Pixel, this->m_Bit });
            auto Sign = this->Emit(spv::OpConvertUToF, F, { Odd });
            auto Twice = this->Emit(spv::OpFAdd, F, { Sign, Sign });
            this->m_Step = this->Emit(spv::OpFSub, F, { this->m_One, Twice });
            this->m_Weight = this->Emit(spv::OpCompositeExtract, F, { P, 3 });
            auto AdjacentW = this->Adjacent(F, this->m_Weight);
            this->m_Inverse = this->Emit(spv::OpFDiv, F,
                { this->m_One, AdjacentW });
            auto Other = this->Peer(C[3], 0);
            if (!Other || this->m_Next >= 0x3fffff)
            {
                return false;
            }
            auto Delta = this->Emit(spv::OpFSub, C[1], { Other, C[3] });
            this->m_Code.insert(this->m_Code.end(), {
                (5u << 16) | this->Multiply(C[1]), C[1], C[2], Delta,
                this->m_Step });
            Trace("SM4 adjacent fragment derivative axis=%c", X ? 'x' : 'y');
            return true;
        }

        explicit FineDerivatives(Words const& Source) : m_Source(Source),
            m_Next(Source[3])
        {
        }

        bool Translate()
        {
            size_t Entry = 0;
            size_t Types = 0;
            size_t Functions = 0;
            uint32_t Pointer = 0;
            std::vector<Line> Components;
            for (size_t I = 5; I < this->m_Source.size();)
            {
                auto C = this->m_Source.data() + I;
                auto Op = static_cast<spv::Op>(*C & 0xffff);
                auto N = *C >> 16;
                bool Result;
                bool Typed;
                spv::HasResultAndType(Op, &Result, &Typed);
                if (Result && N >= (Typed ? 3u : 2u))
                {
                    this->m_Definitions[C[Typed ? 2 : 1]] = C;
                }
                if (Op == spv::OpEntryPoint)
                {
                    if (Entry || N < 4 || N == 65535 ||
                        C[1] != spv::ExecutionModelFragment)
                    {
                        return false;
                    }
                    Entry = I;
                }
                if (Op == spv::OpDecorate && N >= 3)
                {
                    if (C[2] == spv::DecorationBuiltIn && N == 4 &&
                        C[3] == spv::BuiltInFragCoord)
                    {
                        this->m_Position = C[1];
                        this->m_Linear.insert(C[1]);
                    }
                    else if (C[2] == spv::DecorationNoPerspective)
                    {
                        this->m_Linear.insert(C[1]);
                    }
                    else if (C[2] == spv::DecorationFlat)
                    {
                        this->m_Flat.insert(C[1]);
                    }
                    else if (C[2] == spv::DecorationCentroid ||
                        C[2] == spv::DecorationSample ||
                        C[2] == spv::DecorationVolatile ||
                        C[2] == spv::DecorationBuiltIn ||
                        C[2] == spv::DecorationBufferBlock)
                    {
                        this->m_Unsupported.insert(C[1]);
                    }
                }
                if (!Types && Op >= spv::OpTypeVoid && Op <= spv::OpTypePointer)
                {
                    Types = I;
                }
                if (Op == spv::OpTypeFloat && N == 3 && C[2] == 32)
                {
                    this->m_Float = C[1];
                }
                if (Op == spv::OpTypeInt && N == 4 && C[2] == 32 && !C[3])
                {
                    this->m_Unsigned = C[1];
                }
                if (Op == spv::OpTypeVector && N == 4 &&
                    C[2] == this->m_Float && C[3] == 4)
                {
                    this->m_Vector = C[1];
                }
                if (Op == spv::OpTypePointer && N == 4)
                {
                    if (C[2] == spv::StorageClassInput &&
                        C[3] == this->m_Vector)
                    {
                        Pointer = C[1];
                    }
                    if (this->m_Unsupported.count(C[3]))
                    {
                        this->m_Unsupported.insert(C[1]);
                    }
                }
                if (!Functions && Op == spv::OpFunction)
                {
                    Functions = I;
                }
                if (Op == spv::OpStore && N == 3)
                {
                    this->m_Stores[C[1]].push_back(C);
                }
                else if ((Op == spv::OpAccessChain ||
                    Op == spv::OpInBoundsAccessChain) && N == 5)
                {
                    Components.push_back(C);
                }
                else if (Functions && Op != spv::OpLoad && N >= 2)
                {
                    for (uint32_t K = Result ? (Typed ? 3u : 2u) : 1u;
                        K < N; ++K)
                    {
                        this->m_Indirect.insert(C[K]);
                    }
                }
                I += N;
            }
            if (!Entry || Entry >= Types || Types >= Functions ||
                !this->m_Float || this->m_Next >= 0x3fffff - 32)
            {
                return false;
            }
            // A component may be read through a local pointer, but a store
            // through that pointer invalidates the whole-vector definition.
            for (auto I = Components.rbegin(); I != Components.rend(); ++I)
            {
                auto C = *I;
                if (this->m_Stores.count(C[2]) || this->m_Indirect.count(C[2]))
                {
                    this->m_Indirect.insert(C[3]);
                }
            }
            auto First = this->m_Source.begin();
            auto& Code = this->m_Code;
            bool Add = !this->m_Position;
            if (Add)
            {
                this->m_Position = this->m_Next++;
                auto After = Entry + (this->m_Source[Entry] >> 16);
                Code.assign(First, First + After);
                Code[Entry] += 1u << 16;
                Code.push_back(this->m_Position);
                Code.insert(Code.end(), First + After, First + Types);
                Code.insert(Code.end(), { (4u << 16) | spv::OpDecorate,
                    this->m_Position, spv::DecorationBuiltIn,
                    spv::BuiltInFragCoord });
            }
            else
            {
                Code.assign(First, First + Types);
            }
            Code.insert(Code.end(), First + Types, First + Functions);
            if (!this->m_Unsigned)
            {
                this->m_Unsigned = this->m_Next++;
                Code.insert(Code.end(), { (4u << 16) | spv::OpTypeInt,
                    this->m_Unsigned, 32, 0 });
            }
            if (!this->m_Vector)
            {
                this->m_Vector = this->m_Next++;
                Code.insert(Code.end(), { (4u << 16) | spv::OpTypeVector,
                    this->m_Vector, this->m_Float, 4 });
            }
            if (Add)
            {
                if (!Pointer)
                {
                    Pointer = this->m_Next++;
                    Code.insert(Code.end(), { (4u << 16) | spv::OpTypePointer,
                        Pointer, spv::StorageClassInput, this->m_Vector });
                }
                Code.insert(Code.end(), { (4u << 16) | spv::OpVariable,
                    Pointer, this->m_Position, spv::StorageClassInput });
            }
            this->m_One = this->Emit(spv::OpConstant, this->m_Float,
                { 0x3f800000u });
            this->m_Bit = this->Emit(spv::OpConstant, this->m_Unsigned, { 1 });
            for (size_t I = Functions; I < this->m_Source.size();)
            {
                auto C = this->m_Source.data() + I;
                auto Op = static_cast<spv::Op>(*C & 0xffff);
                auto N = *C >> 16;
                if (Op == spv::OpDPdxFine || Op == spv::OpDPdyFine)
                {
                    if (N != 4 || !this->Difference(C))
                    {
                        return false;
                    }
                }
                else
                {
                    Code.insert(Code.end(), C, C + N);
                }
                I += N;
            }
            Code[3] = this->m_Next;
            return true;
        }

    public:
        static bool Lower(Words& Source)
        {
            for (size_t I = 5; I < Source.size(); I += Source[I] >> 16)
            {
                auto Op = Source[I] & 0xffff;
                if (Op == spv::OpDPdxFine || Op == spv::OpDPdyFine)
                {
                    FineDerivatives Pass(Source);
                    if (!Pass.Translate())
                    {
                        Trace("Unsupported adjacent fragment expression");
                        return false;
                    }
                    Source.swap(Pass.m_Code);
                    break;
                }
            }
            return true;
        }
    };
}
