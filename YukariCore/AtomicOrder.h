/*
 * PROJECT:    Yukari
 * FILE:       AtomicOrder.h
 * PURPOSE:    Scalar SPIR-V operations for ordered SM4 execution
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "GroupPhases.h"

namespace Yukari
{
    // Neither SM4 backend has arbitrary interlocked operations. Only lower
    // them together with a schedule that gives a single physical invocation
    // exclusive ownership of the location, including every returned value.
    struct AtomicOrder
    {
        uint32_t Shared = 0;
        uint32_t Storage = 0;
        uint32_t Images = 0;
        uint32_t Barriers = 0;
        uint32_t LocalBarriers = 0;
        bool BufferFence = false;
        bool Loop = false;
        bool Workgroup = false;
        bool Private = false;
        bool Eligible = true;
        bool Required = false;

        bool Prepare(std::vector<uint32_t>& Words, bool LocalCalls,
            bool Subgroups, bool TryPhases, bool Native = false)
        {
            // LowerArithmetic has checked the instruction lengths and bound.
            bool Atomic = false;
            bool NativeStores = false;
            bool CompareOnly = true;
            bool Synchronize = Subgroups;
            bool ImagePointer = false;
            for (size_t N = 5; N < Words.size(); N += Words[N] >> 16)
            {
                auto Op = static_cast<spv::Op>(Words[N] & 0xffff);
                if (Op >= spv::OpAtomicLoad && Op <= spv::OpAtomicXor)
                {
                    Atomic = true;
                    NativeStores |= Native && Op == spv::OpAtomicStore;
                    CompareOnly &= Op == spv::OpAtomicCompareExchange;
                }
                Synchronize |= Op == spv::OpControlBarrier ||
                    Op == spv::OpMemoryBarrier;
                this->Loop |= Op == spv::OpLoopMerge;
                if (Op == spv::OpVariable && Words[N] >> 16 >= 4)
                {
                    this->Workgroup |= Words[N + 3] ==
                        spv::StorageClassWorkgroup;
                    this->Private |= Words[N + 3] == spv::StorageClassPrivate;
                }
                ImagePointer |= Op == spv::OpImageTexelPointer;
            }
            if (!Atomic && !Synchronize && !this->Workgroup)
            {
                // Plain loops may still require ordered storage feedback
                // when one invocation updates multiple output buffers.
                this->Eligible = this->Loop && !this->Private;
                return true;
            }
            // Keep the separate packed-lane proof for relaxed CAS loops.
            // It validates the entire retry and unpack/modify/pack sequence.
            bool Packed = !Native && Atomic && CompareOnly && this->Loop &&
                (!Synchronize || (TryPhases && this->Workgroup &&
                    !Subgroups && !ImagePointer));
            if (TryPhases && Atomic && !Packed)
            {
                return false;
            }
            uint32_t Bound = Words[3];
            std::vector<uint32_t> Values(Bound, UINT32_MAX);
            std::vector<uint32_t> Pointers(Bound);
            std::vector<uint32_t> Element(Bound);
            std::vector<uint32_t> Coordinates;
            uint32_t Texels[2] = {};
            auto Literal = [&](uint32_t Id)
            {
                return Id < Bound ? Values[Id] : UINT32_MAX;
            };
            auto Scope = [&](uint32_t Id)
            {
                return Literal(Id) == spv::ScopeDevice ||
                    Literal(Id) == spv::ScopeWorkgroup;
            };
            constexpr uint32_t Local = spv::MemorySemanticsWorkgroupMemoryMask;
            constexpr uint32_t Buffer = spv::MemorySemanticsUniformMemoryMask;
            constexpr uint32_t Image = spv::MemorySemanticsImageMemoryMask;
            // GLSL groupMemoryBarrier and memoryBarrier include the legacy
            // atomic-counter category even without atomic-counter storage.
            constexpr uint32_t Counter =
                spv::MemorySemanticsAtomicCounterMemoryMask;
            constexpr uint32_t Acquire = spv::MemorySemanticsAcquireMask;
            constexpr uint32_t Release = spv::MemorySemanticsReleaseMask;
            constexpr uint32_t Fence = spv::MemorySemanticsAcquireReleaseMask;
            constexpr uint32_t Regions = Local | Buffer | Image | Counter;
            auto Semantics = [&](uint32_t Bits, bool Load, bool Store)
            {
                auto Order = Bits & ~Regions;
                return (Order == 0 && !Bits) || (!Packed &&
                    ((Order == Acquire && !Store) ||
                        (Order == Release && !Load) ||
                        (Order == Fence && !Load && !Store)));
            };
            uint32_t Integer[2] = {};
            uint32_t One[2] = {};
            uint32_t Boolean = 0;
            uint32_t Next = Bound;
            std::vector<uint32_t> Output;
            // SM5 executes relaxed integer atomics in place. Interlocked
            // alone does not provide acquire or release semantics.
            if (Native && (Subgroups || ImagePointer))
            {
                return false;
            }
            bool Rewrite = !Native && Atomic && !Packed;
            if (Rewrite || NativeStores)
            {
                Output.assign(Words.begin(), Words.begin() + 5);
            }
            bool Function = false;
            for (size_t N = 5; N < Words.size();)
            {
                auto Code = Words.data() + N;
                auto Op = static_cast<spv::Op>(Code[0] & 0xffff);
                uint32_t Length = Code[0] >> 16;
                N += Length;
                if (Op == spv::OpTypeBool && Length == 2)
                {
                    Boolean = Code[1];
                }
                if (Op == spv::OpTypeInt && Length == 4 && Code[2] == 32 &&
                    Code[3] < 2)
                {
                    Integer[Code[3]] = Code[1];
                }
                if (Op == spv::OpConstant && Length == 4 && Code[2] < Bound)
                {
                    Values[Code[2]] = Code[3];
                }
                if (Op == spv::OpTypePointer && Length == 4 && Code[1] < Bound)
                {
                    Pointers[Code[1]] = Code[2];
                    Element[Code[1]] = Code[3];
                }
                if (Op == spv::OpTypeImage && Length >= 9 && Code[1] < Bound &&
                    (Code[3] == spv::Dim1D || Code[3] == spv::Dim2D ||
                        Code[3] == spv::Dim3D || Code[3] == spv::DimCube ||
                        Code[3] == spv::DimBuffer) && !Code[6] &&
                    Code[7] == 2 && (Code[8] == spv::ImageFormatR32ui ||
                        Code[8] == spv::ImageFormatR32i))
                {
                    Element[Code[1]] = Code[2];
                }
                if (Op == spv::OpTypeVector && Length == 4 && Code[3] == 4 &&
                    (Code[2] == Integer[0] || Code[2] == Integer[1]))
                {
                    Texels[Code[2] == Integer[1]] = Code[1];
                }
                if ((Op == spv::OpVariable || Op == spv::OpAccessChain ||
                    Op == spv::OpInBoundsAccessChain) && Length >= 4 &&
                    Code[1] < Bound && Code[2] < Bound)
                {
                    Pointers[Code[2]] = Pointers[Code[1]];
                    Element[Code[2]] = Element[Code[1]];
                    if (Op == spv::OpVariable &&
                        Code[3] == spv::StorageClassWorkgroup && Length != 4)
                    {
                        this->Eligible = false;
                    }
                }
                if (Op == spv::OpFunctionCall && !LocalCalls)
                {
                    this->Eligible = false;
                }
                if (Op == spv::OpControlBarrier || Op == spv::OpMemoryBarrier)
                {
                    bool Control = Op == spv::OpControlBarrier;
                    if (Length != (Control ? 4u : 3u) ||
                        (Control && Literal(Code[1]) != spv::ScopeWorkgroup) ||
                        !Scope(Code[Length - 2]))
                    {
                        this->Eligible = false;
                    }
                    uint32_t Bits = Literal(Code[Length - 1]);
                    if ((!(Bits & Regions) ||
                        !Semantics(Bits, false, false)) && !(Control && !Bits))
                    {
                        this->Eligible = false;
                    }
                    this->Barriers += Control;
                    if (Control && Bits == (Fence | Local) &&
                        Literal(Code[1]) == spv::ScopeWorkgroup &&
                        Literal(Code[2]) == spv::ScopeWorkgroup)
                    {
                        ++this->LocalBarriers;
                    }
                    this->BufferFence |= (Bits & (Buffer | Image)) != 0;
                }
                if (Rewrite && !Function && Op == spv::OpFunction)
                {
                    Function = true;
                    if (Next > 0x3fffff - 5)
                    {
                        return false;
                    }
                    if (!Boolean)
                    {
                        Boolean = Next++;
                        Output.insert(Output.end(), {
                            (2u << 16) | spv::OpTypeBool, Boolean });
                    }
                    for (uint32_t I = 0; I < 2; ++I)
                    {
                        if (Integer[I])
                        {
                            if (ImagePointer && !Texels[I])
                            {
                                Texels[I] = Next++;
                                Output.insert(Output.end(), {
                                    (4u << 16) | spv::OpTypeVector, Texels[I],
                                    Integer[I], 4 });
                            }
                            One[I] = Next++;
                            Output.insert(Output.end(), {
                                (4u << 16) | spv::OpConstant, Integer[I],
                                One[I], 1 });
                        }
                    }
                }
                // Replace the texel pointer with a load of the image. Use
                // its original coordinate for both halves of the update.
                // Require single-sample R32 integer texels.
                if (Op == spv::OpImageTexelPointer && Rewrite)
                {
                    if (Length != 6 || Code[1] >= Bound || Code[2] >= Bound ||
                        Code[3] >= Bound || !Element[Code[3]] ||
                        Element[Code[3]] >= Bound || !Code[4] ||
                        Literal(Code[5]) || Pointers[Code[1]] !=
                            spv::StorageClassImage ||
                        Element[Element[Code[3]]] != Element[Code[1]])
                    {
                        return false;
                    }
                    if (Coordinates.empty())
                    {
                        Coordinates.resize(Bound);
                    }
                    Coordinates[Code[2]] = Code[4];
                    Pointers[Code[2]] = spv::StorageClassImage;
                    Element[Code[2]] = Element[Code[1]];
                    Output.insert(Output.end(), {
                        (4u << 16) | spv::OpLoad, Element[Code[3]],
                        Code[2], Code[3] });
                    continue;
                }
                if (Op < spv::OpAtomicLoad || Op > spv::OpAtomicXor)
                {
                    if (Rewrite || NativeStores)
                    {
                        Output.insert(Output.end(), Code, Code + Length);
                    }
                    continue;
                }
                bool Store = Op == spv::OpAtomicStore;
                bool Cas = Op == spv::OpAtomicCompareExchange;
                bool Unit = Op == spv::OpAtomicIIncrement ||
                    Op == spv::OpAtomicIDecrement;
                uint32_t Size = Store ? 5 : Cas ? 9 :
                    (Unit || Op == spv::OpAtomicLoad) ? 6 : 7;
                if (Length != Size || !Scope(Code[Store ? 2 : 4]) ||
                    !Semantics(Literal(Code[Store ? 3 : 5]),
                        Op == spv::OpAtomicLoad, Store) ||
                    (Cas && !Semantics(Literal(Code[6]), true, false)))
                {
                    return false;
                }
                auto Bits = Literal(Code[Store ? 3 : 5]);
                if ((Native && (Bits || (Cas && Literal(Code[6])))) ||
                    (TryPhases && (Bits || !Cas || Literal(Code[6]))))
                {
                    return false;
                }
                this->BufferFence |= ((Bits | (Cas ? Literal(Code[6]) : 0)) &
                    (Buffer | Image)) != 0;
                uint32_t Address = Code[Store ? 1 : 3];
                if (Address >= Bound || !Element[Address] ||
                    (Element[Address] != Integer[0] &&
                        Element[Address] != Integer[1]) ||
                    (!Store && Element[Address] != Code[1]) ||
                    (!Function && !Packed && !Native) || Next > 0x3fffff - 4)
                {
                    return false;
                }
                uint32_t Coord = Coordinates.empty() ? 0 : Coordinates[Address];
                if (Coord)
                {
                    ++this->Images;
                }
                else if (Pointers[Address] == spv::StorageClassWorkgroup &&
                    !Packed)
                {
                    ++this->Shared;
                }
                else if (Pointers[Address] == spv::StorageClassUniform ||
                    Pointers[Address] == spv::StorageClassStorageBuffer)
                {
                    if (Packed)
                    {
                        continue;
                    }
                    ++this->Storage;
                }
                else
                {
                    return false;
                }
                if (Native)
                {
                    // Both lower to InterlockedExchange. Give each relaxed
                    // store its own unused result so that Cross declares it
                    // again on every HLSL emission pass.
                    if (Store)
                    {
                        Output.insert(Output.end(), {
                            (7u << 16) | spv::OpAtomicExchange,
                            Element[Address], Next++, Address,
                            Code[2], Code[3], Code[4] });
                    }
                    else if (NativeStores)
                    {
                        Output.insert(Output.end(), Code, Code + Length);
                    }
                    continue;
                }
                auto Texel = Texels[Element[Address] == Integer[1]];
                auto Publish = [&](uint32_t Value)
                {
                    if (Coord)
                    {
                        uint32_t Pixel = Next++;
                        Output.insert(Output.end(), {
                            (7u << 16) | spv::OpCompositeConstruct, Texel,
                            Pixel, Value, Value, Value, Value,
                            (4u << 16) | spv::OpImageWrite, Address, Coord,
                            Pixel });
                    }
                    else
                    {
                        Output.insert(Output.end(), {
                            (3u << 16) | spv::OpStore, Address, Value });
                    }
                };
                if (Store)
                {
                    Publish(Code[4]);
                    continue;
                }
                uint32_t Type = Code[1];
                uint32_t Old = Code[2];
                if (Coord)
                {
                    uint32_t Pixel = Next++;
                    Output.insert(Output.end(), {
                        (5u << 16) | spv::OpImageRead, Texel, Pixel, Address,
                        Coord, (5u << 16) | spv::OpCompositeExtract, Type,
                        Old, Pixel, 0 });
                }
                else
                {
                    Output.insert(Output.end(), {
                        (4u << 16) | spv::OpLoad, Type, Old, Address });
                }
                if (Op == spv::OpAtomicLoad)
                {
                    continue;
                }
                uint32_t Value = Unit ? One[Type == Integer[1]] : Code[6];
                spv::Op Action;
                switch (Op)
                {
                case spv::OpAtomicExchange: Action = spv::OpNop; break;
                case spv::OpAtomicIIncrement:
                case spv::OpAtomicIAdd: Action = spv::OpIAdd; break;
                case spv::OpAtomicIDecrement:
                case spv::OpAtomicISub: Action = spv::OpISub; break;
                case spv::OpAtomicAnd: Action = spv::OpBitwiseAnd; break;
                case spv::OpAtomicOr: Action = spv::OpBitwiseOr; break;
                case spv::OpAtomicXor: Action = spv::OpBitwiseXor; break;
                case spv::OpAtomicCompareExchange:
                    Value = Code[8];
                    Action = spv::OpIEqual;
                    break;
                case spv::OpAtomicSMin: Action = spv::OpSGreaterThan; break;
                case spv::OpAtomicUMin: Action = spv::OpUGreaterThan; break;
                case spv::OpAtomicSMax: Action = spv::OpSLessThan; break;
                case spv::OpAtomicUMax: Action = spv::OpULessThan; break;
                default: return false;
                }
                if (Action != spv::OpNop)
                {
                    bool Select = Cas || (Op >= spv::OpAtomicSMin &&
                        Op <= spv::OpAtomicUMax);
                    uint32_t Result = Next++;
                    Output.insert(Output.end(), {
                        (5u << 16) | Action, Select ? Boolean : Type,
                        Result, Old, Value });
                    if (Select)
                    {
                        Output.insert(Output.end(), {
                            (6u << 16) | spv::OpSelect, Type, Next,
                            Result, Cas ? Code[7] : Value, Old });
                        Result = Next++;
                    }
                    Value = Result;
                }
                Publish(Value);
            }
            if (Rewrite || NativeStores)
            {
                Output[3] = Next;
                Words.swap(Output);
            }
            this->Required = Rewrite || this->BufferFence || Subgroups;
            this->Eligible &= !Packed;
            return !this->Required || this->Eligible;
        }
    };
}
