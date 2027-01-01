/*
 * PROJECT:    Yukari
 * FILE:       DrawBatch.h
 * PURPOSE:    Reuse native inputs across consecutive graphics draws
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "Graphics.h"
#include "Queries.h"

namespace Yukari
{
    inline VkResult PrepareConstants(
        NativeDevice const& Native,
        DrawCache* Cache,
        ComPtr<IUnknown>& Target,
        void const* Data,
        uint32_t Bytes)
    {
        if (!Cache)
        {
            return CreateConstants(Native, Target, Data, Bytes);
        }
        auto Prepare = [&](auto& Entries)
        {
            if (auto Object = Entries.Find(Data, Bytes))
            {
                Target = Object;
                return VK_SUCCESS;
            }
            auto Result = CreateConstants(Native, Target, Data, Bytes);
            if (Result == VK_SUCCESS)
            {
                Entries.Store(Data, Bytes, Target);
            }
            return Result;
        };
        return Bytes <= PushBytes ? Prepare(Cache->Small) :
            Prepare(Cache->Uniforms);
    }

    // The executor owns one batch of adjacent direct draws. No writer,
    // secondary invocation or queue suspension can occur inside the batch.
    // Only the conversion program, not its output, survives the batch.
    struct DrawBatch
    {
        ComPtr<IUnknown> Expanded;
        DrawConstants Held;
        bool Bound = false;

        static bool NativeInput(VkBuffer_T const* Buffer)
        {
            return Buffer && Buffer->Memory && !Buffer->Memory->HostVisible &&
                Buffer->Size == Buffer->Memory->Size &&
                Buffer->Size <= PartBytes;
        }

        // Exclude auxiliary passes, shader stores and temporary native
        // states. They may replace bindings or depend on per-draw objects.
        static bool SinglePass(VkPipeline_T const& Pipeline)
        {
            return !Pipeline.Discard && !Pipeline.VertexWriter &&
                !Pipeline.FragmentWriter && !Pipeline.Coverage &&
                !Pipeline.CoverageInput &&
                Pipeline.FragmentCounter == UINT32_MAX &&
                Pipeline.RasterSamples == VK_SAMPLE_COUNT_1_BIT &&
                !Pipeline.LoadCount && !Pipeline.InputCount &&
                !Pipeline.SplitInstances && !Pipeline.LineGeometry &&
                !Pipeline.PrimitiveRestart && !Pipeline.SeparateAlpha &&
                Pipeline.Topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN &&
                !Pipeline.DynamicBias && !Pipeline.DynamicReadMask &&
                !Pipeline.DynamicWriteMask && !Pipeline.FaceViews &&
                !Pipeline.SamplePlanes && !Pipeline.VertexMap.FaceViews &&
                !Pipeline.VertexMap.SamplePlanes;
        }

        static bool Compatible(
            Draw const& First,
            Draw const& Next)
        {
            auto const& A = First.State;
            auto const& B = Next.State;
            if (!A.Frame || A.Frame != B.Frame || A.Pipeline != B.Pipeline ||
                !SinglePass(*A.Pipeline) || First.Indexed != Next.Indexed ||
                First.SplitFaces || Next.SplitFaces ||
                A.Pass->ViewMask || B.Pass->ViewMask ||
                A.Pass->ColorCount != B.Pass->ColorCount ||
                A.Pass->Depth.attachment != B.Pass->Depth.attachment)
            {
                return false;
            }
            if (First.Indexed && (!NativeInput(A.Indices) ||
                A.Indices != B.Indices || A.IndexOffset != B.IndexOffset ||
                A.IndexBytes != B.IndexBytes || First.First != Next.First ||
                First.Count != Next.Count))
            {
                return false;
            }
            for (uint32_t I = 0; I < VertexSlots; ++I)
            {
                if (A.Pipeline->AttributeEnd[I] &&
                    (!NativeInput(A.Vertices[I]) ||
                    A.Vertices[I] != B.Vertices[I] ||
                    A.Offsets[I] != B.Offsets[I]))
                {
                    return false;
                }
            }
            for (uint32_t I = 0; I < A.Pass->ColorCount; ++I)
            {
                auto Slot = A.Pass->Ref(I).attachment;
                if (Slot != B.Pass->Ref(I).attachment ||
                    (Slot != VK_ATTACHMENT_UNUSED &&
                        Packed16(A.Target(Slot).Image->Format)))
                {
                    return false;
                }
            }
            // Base vertex, first instance and push data are consumed anew
            // for every draw, even when the native input assembly is shared.
            return A.Reference[0] == B.Reference[0] &&
                !::memcmp(&A.Area, &B.Area, sizeof(A.Area)) &&
                !::memcmp(&A.Viewport, &B.Viewport, sizeof(A.Viewport)) &&
                !::memcmp(&A.Scissor, &B.Scissor, sizeof(A.Scissor)) &&
                !::memcmp(A.Blend, B.Blend, sizeof(A.Blend)) &&
                !::memcmp(A.Descriptors, B.Descriptors,
                    sizeof(A.Descriptors)) &&
                !::memcmp(A.Dynamic, B.Dynamic, sizeof(A.Dynamic));
        }
    };

    void EndDrawBatch(NativeDevice const& Native);

    template<typename Context>
    VkResult DrawInstances(
        NativeDevice const& Native,
        Context* Device,
        Draw const& Command,
        IndexInput const& Indices,
        bool Depth,
        DrawConstants& Constants)
    {
        if (Command.Indexed)
        {
            Device->DrawIndexedInstanced(Command.Count, Command.Instances,
                Indices.First, Command.BaseVertex, 0);
        }
        else
        {
            Device->DrawInstanced(Command.Count, Command.Instances,
                Command.First, 0);
        }
        VkResult Result = VK_SUCCESS;
        if (Command.Samples)
        {
            Result = CollectSamples(Native, *Command.Samples);
        }
        if (Command.Batch && Constants.Vertex.Direct && Constants.Pixel.Direct)
        {
            // D3D10 does not take references to the objects bound by setters.
            // Retire the previous inputs only after replacing their bindings.
            Command.Batch->Held = std::move(Constants);
            Command.Batch->Bound = true;
        }
        else
        {
            Device->ClearState();
            if (Command.Batch)
            {
                Command.Batch->Bound = false;
            }
        }
        Trace("%s %s vertices=%u instances=%u depth=%u indexed=%u discard=%u",
            Backend.Name, Command.Blit ? "blit" : "draw", Command.Count,
            Command.Instances, Depth ? 1u : 0u, Command.Indexed ? 1u : 0u,
            Command.State.Pipeline->Discard ? 1u : 0u);
        return Result;
    }

    inline VkResult WidenIndices(
        NativeDevice const& Native,
        Draw const& Command,
        ID3DBlob* Shader,
        IUnknown* Source,
        ComPtr<IUnknown>& Output)
    {
        auto Batch = Command.Batch;
        if (Batch && Batch->Expanded)
        {
            Output = Batch->Expanded;
            Trace("Reused index stream count=%u", Command.Count);
            return VK_SUCCESS;
        }
        IndexStream Plan;
        Plan.Shader = Shader;
        Plan.Count = Command.Count;
        Plan.First = Command.First;
        Plan.Offset = Command.State.IndexOffset;
        Plan.Source = Source;
        Plan.Program = &Command.State.Indices->Device->WidenIndices;
        auto Result = StreamIndices(Native, Plan, Output);
        if (Result == VK_SUCCESS && Batch)
        {
            Batch->Expanded = Output;
        }
        return Result;
    }

    template<
        typename Buffer,
        typename View,
        typename Sampler,
        typename Context>
    VkResult BindDrawInputs(
        NativeDevice const& Native,
        Context* Device,
        Draw const& Command,
        DrawConstants& Constants)
    {
        auto const& State = Command.State;
        if (Command.Batch && Command.Batch->Bound)
        {
            Trace("%s retained draw state", Backend.Name);
        }
        auto Status = BindResources(Native, Command, Constants);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        auto& Pixel = Constants.Buffers[PushSlot];
        Status = PrepareConstants(Native, Constants.Cache, Pixel,
            State.FragmentPush, PushBytes);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        Status = PrepareConstants(Native, Constants.Cache,
            Constants.VertexPush, State.VertexPush, PushBytes);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        auto Previous = Command.Batch && Command.Batch->Bound ?
            &Command.Batch->Held : nullptr;
        if (!Previous || Previous->Buffers[PushSlot].Get() != Pixel.Get())
        {
            auto Data = static_cast<Buffer*>(Pixel.Get());
            Device->PSSetConstantBuffers(PushSlot, 1, &Data);
        }
        if (!Previous ||
            Previous->VertexPush.Get() != Constants.VertexPush.Get())
        {
            auto Data = static_cast<Buffer*>(Constants.VertexPush.Get());
            Device->VSSetConstantBuffers(PushSlot, 1, &Data);
        }
        auto Base = static_cast<Buffer*>(Constants.VertexBase.Get());
        if (Base && (!Previous || Base != Previous->VertexBase.Get()))
        {
            Device->VSSetConstantBuffers(VertexBaseSlot, 1, &Base);
        }
        Constants.Vertex.Bind<Buffer, View, Sampler>(Device, true,
            Previous ? &Previous->Vertex : nullptr);
        Constants.Pixel.Bind<Buffer, View, Sampler>(Device, false,
            Previous ? &Previous->Pixel : nullptr);
        return VK_SUCCESS;
    }
}
