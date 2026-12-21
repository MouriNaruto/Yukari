/*
 * PROJECT:    Yukari
 * FILE:       PrimitiveList.h
 * PURPOSE:    Assemble Vulkan fans and ordered strips into native lists
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "Graphics.h"
#include <cstdio>
#include <cstring>

namespace Yukari
{
    inline void SelectInstance(Draw const& Source, Draw& Target, uint32_t I)
    {
        auto& State = Target.State;
        auto Pipeline = State.Pipeline;
        Target.Instances = 1;
        Target.FirstInstance = Source.FirstInstance + I;
        for (uint32_t N = 0; N < VertexSlots; ++N)
        {
            if (Pipeline->InstanceRate[N] && Pipeline->AttributeEnd[N])
            {
                uint64_t Offset = Source.State.Offsets[N] +
                    uint64_t(I) * Pipeline->Stride[N];
                State.Offsets[N] = static_cast<uint32_t>(
                    std::min<uint64_t>(Offset, State.Vertices[N]->Size));
            }
        }
    }

    // Native lists do not split on a restart token. Start a new list
    // after each cut, omitting any partial primitive before it. Resolve
    // the index range at submission just as for fans and ordered strips.
    template<class Submit>
    VkResult RestartList(VkDevice Device, Draw const& Command, Submit Issue)
    {
        auto const& State = Command.State;
        auto Buffer = State.Indices;
        auto Status = Buffer->Memory->AccessMirror();
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        auto Unit = State.IndexBytes;
        auto Cut = Unit == 2 ? 65535u : UINT32_MAX;
        auto Data = Buffer->Memory->Host + Buffer->Offset + State.IndexOffset +
            Command.First * Unit;
        auto Pipeline = *State.Pipeline;
        Pipeline.PrimitiveRestart = false;
        auto Width = Pipeline.Topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST ?
            1u : Pipeline.Topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ? 2u : 3u;
        auto Batch = Command;
        Batch.State.Pipeline = &Pipeline;
        for (uint32_t I = 0; I < Command.Instances; ++I)
        {
            SelectInstance(Command, Batch, I);
            for (uint32_t Start = 0; Start < Command.Count;)
            {
                uint32_t End = Start;
                for (; End < Command.Count; ++End)
                {
                    uint32_t Value = 0;
                    ::memcpy(&Value, Data + End * Unit, Unit);
                    if (Value == Cut)
                    {
                        break;
                    }
                }
                Batch.First = Command.First + Start;
                Batch.Count = (End - Start) / Width * Width;
                if (Batch.Count)
                {
                    Status = Issue(Device, Batch);
                    if (Status != VK_SUCCESS)
                    {
                        return Status;
                    }
                }
                Start = End + 1;
            }
        }
        return VK_SUCCESS;
    }

    // Each VS invocation streams exactly one list primitive. Keep the
    // Vulkan provoking vertex first, even for odd triangles in a strip.
    inline VkResult ListProgram(NativeDevice const& Native, uint32_t Kind,
        bool Indexed, ComPtr<ID3DBlob>& Code)
    {
        constexpr char Program[] = R"(
cbuffer Batch : register(b0) { uint origin; uint skip; };
Buffer<uint> indices : register(t0);
uint get(uint k) { return %s; }
uint%u main(uint i : SV_VertexID) : TEXCOORD0
{
    return %s;
}
)";
        auto Source = Indexed ? "indices.Load(k)" : "origin + k + skip";
        auto Value = Kind == 0 ? "uint2(get(i), get(i + 1))" : Kind == 1 ?
            "uint3(get(i), get(i + 1 + (i & 1)), get(i + 2 - (i & 1)))" :
            Indexed ? "uint3(get(i + 1), get(i + 2), get(0))" :
            "uint3(get(i + 1), get(i + 2), origin)";
        char Text[512];
        int Size = ::sprintf_s(Text, Program, Source, Kind ? 3u : 2u, Value);
        if (Size < 0)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        return CompileGraphicsShader(Native, VK_SHADER_STAGE_VERTEX_BIT,
            Text, Size, Code);
    }

    template<class Submit>
    VkResult AssembleList(VkDevice Device, Draw const& Command, Submit Issue)
    {
        auto const& State = Command.State;
        auto Pipeline = *State.Pipeline;
        bool Fan = Pipeline.Topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        bool Line = Pipeline.Topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        bool Restart = Command.Indexed && Pipeline.PrimitiveRestart;
        auto Kind = Line ? 0u : Fan ? 2u : 1u;
        auto& Code = Device->ListVertex[Kind][Command.Indexed];
        if (!Code)
        {
            auto Result = ListProgram(Device->Native, Kind, Command.Indexed,
                Code);
            if (Result != VK_SUCCESS)
            {
                Code.Reset();
                return Result;
            }
        }
        auto Unit = State.IndexBytes;
        uint8_t const* Data = nullptr;
        if (Command.Indexed)
        {
            auto Buffer = State.Indices;
            auto Result = Buffer->Memory->AccessMirror();
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
            Data = Buffer->Memory->Host + Buffer->Offset + State.IndexOffset +
                Command.First * Unit;
        }
        Pipeline.Topology = Line ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST :
            VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        Pipeline.Strip = Pipeline.PrimitiveRestart = false;
        auto Batch = Command;
        Batch.State.Pipeline = &Pipeline;
        Batch.State.IndexOffset = Batch.First = 0;
        Batch.State.IndexBytes = 4;
        Batch.Indexed = true;
        IndexStream Plan;
        Plan.Shader = Code.Get();
        Plan.Width = Line ? 2u : 3u;
        auto Overlap = Plan.Width - 1;
        constexpr uint32_t Window = MaxTexels - 2;
        static_assert(Window % 2 == 0); // Preserve strip parity across batches.
        Trace("Assemble list kind=%u count=%u indexed=%u restart=%u unit=%u",
            Kind, Command.Count, Command.Indexed ? 1u : 0u, Restart ? 1u : 0u,
            Data ? Unit : 0u);
        for (uint32_t I = 0; I < Command.Instances; ++I)
        {
            SelectInstance(Command, Batch, I);
            for (uint32_t Start = 0; Start < Command.Count;)
            {
                // Only split on restart tokens at submission. Copy the
                // original index bytes unchanged, including a non-restart
                // 0xffff. The GPU forms the final R32 index stream.
                uint32_t End = Command.Count;
                if (Restart)
                {
                    auto Cut = Unit == 2 ? 65535u : UINT32_MAX;
                    for (End = Start; End < Command.Count; ++End)
                    {
                        uint32_t Value = 0;
                        ::memcpy(&Value, Data + End * Unit, Unit);
                        if (Value == Cut)
                        {
                            break;
                        }
                    }
                }
                uint32_t Skip = 0;
                while (End - Start - Skip > Overlap)
                {
                    Plan.Count = std::min(Window, End - Start - Skip - Overlap);
                    Batch.Count = Plan.Count * Plan.Width;
                    VkBufferView_T Input;
                    ComPtr<IUnknown> Base;
                    auto const& Native = Device->Native;
                    if (Data)
                    {
                        Input.Bytes = (Plan.Count + Overlap) * Unit;
                        Input.Format = Unit == 2 ? VK_FORMAT_R16_UINT :
                            VK_FORMAT_R32_UINT;
                        auto Result = CreateTexels(Native, Input);
                        if (Result != VK_SUCCESS)
                        {
                            return Result;
                        }
                        uint32_t Head = Fan ? Unit : 0;
                        if (Head)
                        {
                            Upload(Native, Input.Native, 0, Head,
                                Data + Start * Unit);
                        }
                        Upload(Native, Input.Native, Head, Input.Bytes - Head,
                            Data + (Start + Skip) * Unit + Head);
                    }
                    else
                    {
                        uint32_t Params[] = { Command.First, Skip, 0, 0 };
                        auto Result = CreateConstants(Native, Base, Params,
                            sizeof(Params));
                        if (Result != VK_SUCCESS)
                        {
                            return Result;
                        }
                    }
                    Plan.Constants = Base.Get();
                    Plan.Source = Input.View.Get();
                    ComPtr<IUnknown> Output;
                    auto Result = StreamIndices(Native, Plan, Output);
                    if (Result != VK_SUCCESS)
                    {
                        return Result;
                    }
                    Batch.List = Output.Get();
                    Result = Issue(Device, Batch);
                    if (Result != VK_SUCCESS)
                    {
                        return Result;
                    }
                    Skip += Plan.Count;
                }
                if (End == Command.Count)
                {
                    break;
                }
                Start = End + 1;
            }
        }
        return VK_SUCCESS;
    }
}
