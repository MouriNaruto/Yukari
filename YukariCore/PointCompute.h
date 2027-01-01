/*
 * PROJECT:    Yukari
 * FILE:       PointCompute.h
 * PURPOSE:    Independent invocations with optional GPU point scatter
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "Scatter.h"
#include "Checkpoints.h"
#include "PointStorage.h"
#include <cstring>
#include <string>

namespace Yukari::Points
{
    struct GridConstants
    {
        Yukari::DispatchInfo Info;
        UINT GroupWidth;
        UINT FirstX;
        UINT FirstY;
        UINT LocalWidthOrStreams;
        UINT LocalHeight;
        UINT Width;
        UINT Height;
        UINT Words;
        UINT GroupHeight;
        UINT FirstZ;
        UINT Skip;
        UINT Instances;
        Yukari::DispatchOrigin Base;
        UINT FirstElement;
    };

    static_assert(offsetof(GridConstants, Base) ==
        sizeof(Yukari::DispatchInfo) + 3 * 16);
    static_assert(sizeof(GridConstants) == sizeof(Yukari::DispatchInfo) + 64);

    inline bool MakeVertexEntry(
        VkPipeline_T const& Pipeline,
        std::string& Source)
    {
        bool HasInputs = Pipeline.GlobalId || Pipeline.GroupId ||
            Pipeline.LocalId || Pipeline.LocalIndex;
        auto Begin = Source.find("[numthreads(");
        auto End = Source.find(")]\nvoid main(", Begin);
        if (Begin == std::string::npos || End == std::string::npos)
        {
            return false;
        }
        Source.erase(Begin, End + 2 - Begin);
        Yukari::AddGrid(Source, R"(
    uint GroupWidth;
    uint FirstX;
    uint FirstY;
    uint LocalWidth;
    uint LocalHeight;
    uint Width;
    uint Height;
    uint Words;
    uint GroupHeight;
    uint FirstZ;
    uint YukariSkip;
    uint YukariInstances;
    uint3 YukariOrigin;
    uint YukariFirstElement;
)");
        if (Pipeline.Storage)
        {
            Source += R"(
struct YukariPoint
{
    float4 Position : SV_Position;
    nointerpolation uint Value : TEXCOORD0;
};
YukariPoint YukariInvoke(uint Vertex : SV_VertexID,
    uint Instance : SV_InstanceID)
{
)";
        }
        else
        {
            Source += R"(
float4 YukariInvoke(uint Vertex : SV_VertexID,
    uint Instance : SV_InstanceID) : SV_Position
{
)";
        }
        if (HasInputs)
        {
            Source += R"(
    uint Index = FirstX + Instance;
    uint Row = FirstY + Index / GroupWidth;
    uint3 Group = uint3(Index % GroupWidth, Row % GroupHeight,
        FirstZ + Row / GroupHeight) + YukariOrigin;
    uint3 Local = uint3(Vertex % LocalWidth, Vertex / LocalWidth % LocalHeight,
        Vertex / (LocalWidth * LocalHeight));
    SPIRV_Cross_Input Input;
)";
            if (Pipeline.GlobalId)
            {
                Source += "    Input.gl_GlobalInvocationID = Group * "
                    "uint3(LocalWidth, LocalHeight, " +
                    std::to_string(Pipeline.LocalSizeZ) + ") + Local;\n";
            }
            if (Pipeline.GroupId)
            {
                Source += "    Input.gl_WorkGroupID = Group;\n";
            }
            if (Pipeline.LocalId)
            {
                Source += "    Input.gl_LocalInvocationID = Local;\n";
            }
            if (Pipeline.LocalIndex)
            {
                Source += "    Input.gl_LocalInvocationIndex = Vertex;\n";
            }
            Source += "    main(Input);\n";
        }
        else
        {
            Source += "    main();\n";
        }
        if (Pipeline.Storage)
        {
            // Rasterize at the center of the destination word. Clip a
            // missing or out-of-range store rather than wrapping the address.
            // Bound by this draw, too: even a uniform store must consume
            // SV_InstanceID or the driver can reuse a cached vertex.
            Source += R"(
    YukariPoint Result;
    uint Absolute = YukariByte >> 2;
    uint Word = Absolute - YukariFirstElement;
    float2 Center = float2(Word % Width, Word / Width) + 0.5f;
    float2 XY = Center * float2(2.0f / Width, -2.0f / Height) + float2(-1, 1);
    bool Valid = Instance < YukariInstances &&
        Absolute < YukariWritable &&
        Word < Words;
    Result.Position = float4(Valid ? XY : float2(2, 2), 0.5f, 1.0f);
    Result.Value = YukariWord;
    return Result;
}
)";
        }
        else
        {
            Source += R"(
    return float4(float(Vertex), float(Instance), 0.0f, 1.0f);
}
)";
        }
        return true;
    }

    template<class Api>
    struct Storage
    {
        ComPtr<typename Api::Texture> Texture;
        ComPtr<typename Api::Target> Target;
        ComPtr<typename Api::Texture> Staging;
        ComPtr<typename Api::Texture> Snapshot;
        ComPtr<typename Api::View> Read;
        ComPtr<typename Api::Buffer> Stream;

        VkResult Create(
            NativeDevice const& Native,
            typename Api::Device* Device,
            typename Api::Context* Context,
            Yukari::StorageSpan const& Output,
            GridConstants& Grid,
            VkPipeline_T const& Pipeline,
            OutputWindow const& Window)
        {
            UINT ElementBytes = 4 / Pipeline.Lanes;
            Grid.Words = Output.Bytes / ElementBytes;
            bool Flag = Pipeline.ScatterLimit && !Pipeline.PointBound;
            UINT Elements = Grid.Words + (Flag ? 1 : 0);
            Grid.Width = std::min(Elements, PointExtent);
            Grid.Height = (Elements + Grid.Width - 1) / Grid.Width;
            if (Grid.Height > PointExtent)
            {
                return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
            ComputeTarget* Cache = nullptr;
            if (!Pipeline.CheckpointWords && !Window.Multiple)
            {
                Cache = Native.Workspace.Select(
                    Output.Bytes,
                    Pipeline.Lanes,
                    Output.Resident,
                    Flag);
            }
            if (Cache && Cache->Resource)
            {
                this->Texture = static_cast<typename Api::Texture*>(
                    Cache->Resource.Get());
                this->Target = static_cast<typename Api::Target*>(
                    Cache->Write.Get());
                this->Staging = static_cast<typename Api::Texture*>(
                    Cache->Staging.Get());
                this->Read = static_cast<typename Api::View*>(
                    Cache->Read.Get());
                this->Stream = static_cast<typename Api::Buffer*>(
                    Cache->Stream.Get());
            }
            else
            {
                auto Status = this->Allocate(Device, Grid, Pipeline, Output);
                if (Status != VK_SUCCESS)
                {
                    return Status;
                }
                if (Cache)
                {
                    Cache->Resource = this->Texture;
                    Cache->Write = this->Target;
                    Cache->Read = this->Read;
                    Cache->Staging = this->Staging;
                    Cache->Stream = this->Stream;
                }
            }
            if (Output.Resident)
            {
                auto Status = TransferProgram<Api>(
                    Native, Device, Pipeline.Lanes, false);
                if (Status != VK_SUCCESS || Window.Overwrite)
                {
                    return Status;
                }
                return InitializeTarget<Api>(
                    Native,
                    Device,
                    Context,
                    Pipeline.Lanes,
                    Grid.Width,
                    Grid.Height,
                    Output,
                    this->Target.Get());
            }
            if (!Window.Overwrite)
            {
                this->Upload(Context, Grid, Output, ElementBytes);
            }
            return VK_SUCCESS;
        }

        VkResult Allocate(
            typename Api::Device* Device,
            GridConstants const& Grid,
            VkPipeline_T const& Pipeline,
            StorageSpan const& Output)
        {
            typename Api::TextureDesc Info = {};
            Info.Width = Grid.Width;
            Info.Height = Grid.Height;
            Info.MipLevels = 1;
            Info.ArraySize = 1;
            Info.Format = Pipeline.Lanes == 1 ? DXGI_FORMAT_R32_UINT :
                Pipeline.Lanes == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R8_UINT;
            Info.SampleDesc.Count = 1;
            Info.BindFlags = Api::RenderTarget;
            if (Output.Resident)
            {
                Info.BindFlags |= Api::Resource;
            }
            HRESULT Result = Device->CreateTexture2D(&Info, nullptr,
                &this->Texture);
            if (SUCCEEDED(Result))
            {
                Result = Device->CreateRenderTargetView(this->Texture.Get(),
                    nullptr, &this->Target);
            }
            if (SUCCEEDED(Result) && Output.Resident)
            {
                Result = Device->CreateShaderResourceView(
                    this->Texture.Get(), nullptr, &this->Read);
                if (SUCCEEDED(Result))
                {
                    typename Api::BufferDesc Buffer = {};
                    Buffer.ByteWidth = Output.Bytes;
                    Buffer.BindFlags = Api::StreamOutput;
                    Result = Device->CreateBuffer(&Buffer, nullptr,
                        &this->Stream);
                }
                // A continuation needs just its flag, never the payload.
                Info.Width = 1;
                Info.Height = 1;
            }
            if (SUCCEEDED(Result) &&
                (!Output.Resident ||
                    (Pipeline.ScatterLimit && !Pipeline.PointBound)))
            {
                if (Pipeline.CheckpointWords)
                {
                    Info.BindFlags = Api::Resource;
                    if (FAILED(Device->CreateTexture2D(&Info, nullptr,
                        &this->Snapshot)) || FAILED(Device->
                            CreateShaderResourceView(this->Snapshot.Get(),
                                nullptr, &this->Read)))
                    {
                        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
                    }
                }
                Info.Usage = Api::Staging;
                Info.BindFlags = 0;
                Info.CPUAccessFlags = Api::Read;
                Result = Device->CreateTexture2D(&Info, nullptr,
                    &this->Staging);
            }
            if (FAILED(Result))
            {
                Trace("%s storage creation failed: 0x%08lX",
                    Backend.Name, Result);
                return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
            return VK_SUCCESS;
        }

        void Upload(
            typename Api::Context* Context,
            GridConstants const& Grid,
            StorageSpan const& Output,
            UINT ElementBytes)
        {
            // Preserve inactive words. Never upload beyond a partial last row.
            UINT Rows = Grid.Words / Grid.Width;
            UINT Tail = Grid.Words % Grid.Width;
            UINT Pitch = Grid.Width * ElementBytes;
            if (Rows)
            {
                typename Api::Box Box = { 0, 0, 0, Grid.Width, Rows, 1 };
                Context->UpdateSubresource(this->Texture.Get(), 0, &Box,
                    Output.Data, Pitch, 0);
            }
            if (Tail)
            {
                typename Api::Box Box = { 0, Rows, 0, Tail, Rows + 1, 1 };
                Context->UpdateSubresource(this->Texture.Get(), 0, &Box,
                    Output.Data + Rows * Pitch, Tail * ElementBytes, 0);
            }
        }
    };

    // The event follows the draws, their stream outputs and the copies.
    // Check each real counter before the caller can map or signal anything.
    template<class Api>
    VkResult Retire(NativeDevice const& Native)
    {
        auto& Workspace = Native.Workspace;
        for (uint32_t N = 0; N < Workspace.Pending; ++N)
        {
            auto const& Item = Workspace.Counters[N];
            auto Query = static_cast<typename Api::Query*>(Item.Query.Get());
            typename Api::Statistics Actual = {};
            if (Api::ReadCounter(Native, Query, Actual) != VK_SUCCESS ||
                Actual.VSInvocations != Item.Invocations ||
                Actual.GSInvocations != Item.Invocations ||
                (Item.Invocations <= UINT64_MAX / Item.Bound &&
                    Actual.GSPrimitives > Item.Invocations * Item.Bound))
            {
                return VK_ERROR_DEVICE_LOST;
            }
            Trace(
                "Point statistics slot=%u VSInvocations=%llu "
                "GSInvocations=%llu PSInvocations=%llu points=%llu",
                N,
                Actual.VSInvocations,
                Actual.GSInvocations,
                Actual.PSInvocations,
                Actual.GSPrimitives);
        }
        Workspace.Pending = 0;
        return VK_SUCCESS;
    }

    template<class Api>
    VkResult Create(ComputeCompiler const& Compiler, char const* Source,
        size_t Length, VkPipeline_T& Pipeline);

    template<class Api>
    VkResult Dispatch(
        NativeDevice const& Native,
        VkPipeline_T const& Pipeline,
        ComputeBindings const& Bindings,
        OutputWindow const& Window,
        uint32_t X,
        uint32_t Y,
        uint32_t Z);
}

template<class Api>
VkResult Yukari::Points::Create(ComputeCompiler const& Compiler,
    char const* Source, size_t Length, VkPipeline_T& Pipeline)
{
    ComPtr<typename Api::Device> Device;
    if (FAILED(Compiler.Device->Native.Device.As(&Device)))
    {
        return VK_ERROR_DEVICE_LOST;
    }
    std::string VertexSource(Source, Length);
    if (Pipeline.ScatterLimit)
    {
        if (!MakeScatterEntry(Pipeline, VertexSource))
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        ComPtr<ID3DBlob> Geometry;
        auto Status = Compiler.Compile(VK_SHADER_STAGE_GEOMETRY_BIT,
            Pipeline, VertexSource.data(), VertexSource.size(), Geometry);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        ComPtr<typename Api::Geometry> Object;
        auto Create = [&](typename Api::Geometry** Target)
        {
            return Api::CreateGeometry(Device.Get(), Geometry.Get(), Target);
        };
        if (FAILED(Compiler.Device->Programs.Acquire(
            Geometry.Get(), Object, Create)))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        Pipeline.Geometry = Object;
        VertexSource = "uint2 YukariInvoke(uint v : SV_VertexID, "
            "uint i : SV_InstanceID) : TEXCOORD0 { return uint2(v, i); }";
    }
    else if (!MakeVertexEntry(Pipeline, VertexSource))
    {
        Trace("Unsupported compute entry signature");
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    ComPtr<ID3DBlob> Code;
    VkResult Status = Compiler.Compile(VK_SHADER_STAGE_COMPUTE_BIT,
        Pipeline, VertexSource.data(), VertexSource.size(), Code);
    if (Status != VK_SUCCESS)
    {
        return Status;
    }
    ComPtr<typename Api::Vertex> Shader;
    auto CreateVertex = [&](typename Api::Vertex** Target)
    {
        return Api::CreateVertex(Device.Get(), Code.Get(), Target);
    };
    if (FAILED(Compiler.Device->Programs.Acquire(
        Code.Get(), Shader, CreateVertex)))
    {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (Pipeline.Storage)
    {
        constexpr char Pixel[] =
            "uint main(float4 position : SV_Position, "
            "nointerpolation uint value : TEXCOORD0) : SV_Target"
            " { return value; }";
        ComPtr<ID3DBlob> Pass;
        Status = Compiler.Compile(VK_SHADER_STAGE_FRAGMENT_BIT,
            Pipeline, Pixel, sizeof(Pixel) - 1, Pass);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        ComPtr<typename Api::Pixel> Ps;
        auto Create = [&](typename Api::Pixel** Target)
        {
            return Api::CreatePixel(Device.Get(), Pass.Get(), Target);
        };
        if (FAILED(Compiler.Device->Programs.Acquire(Pass.Get(), Ps, Create)))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        Pipeline.PixelShader = Ps;
    }
    Pipeline.Shader = Shader;
    auto Profile = Compiler.Device->Native.Options.Profile(
        VK_SHADER_STAGE_VERTEX_BIT);
    Trace("Compute profile=%s verified local=%u,%u,%u storage=%u "
        "scatter=%u phases=%u", Profile, Pipeline.LocalSizeX,
        Pipeline.LocalSizeY, Pipeline.LocalSizeZ, Pipeline.Storage ? 1u : 0u,
        Pipeline.Geometry ? 1u : 0u, Pipeline.GroupPhases ? 1u : 0u);
    return VK_SUCCESS;
}

template<class Api>
VkResult Yukari::Points::Dispatch(
    NativeDevice const& Native,
    VkPipeline_T const& Pipeline,
    ComputeBindings const& Bindings,
    OutputWindow const& Window,
    uint32_t X,
    uint32_t Y,
    uint32_t Z)
{
    using BufferType = typename Api::Buffer;
    using ViewType = typename Api::View;
    ComPtr<typename Api::Device> Device;
    if (FAILED(Native.Device.As(&Device)))
    {
        return VK_ERROR_DEVICE_LOST;
    }
    auto Context = static_cast<typename Api::Context*>(Native.Commands.Get());
    auto Query = static_cast<typename Api::Query*>(Native.Statistics.Get());
    auto& Workspace = Native.Workspace;
    ComPtr<BufferType> Parameters;
    if (FAILED(Constants<Api>(Device.Get(), Workspace.Grid,
        sizeof(GridConstants), Parameters)))
    {
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    auto GridBuffer = Parameters.Get();
    GridConstants Grid = {};
    Grid.Info = Bindings.Info;
    Grid.GroupWidth = X;
    Grid.GroupHeight = Y;
    Grid.Base = Bindings.Base;
    Grid.Base.X += Window.FirstGroup;
    Grid.LocalWidthOrStreams = Pipeline.LocalSizeX;
    Grid.LocalHeight = Pipeline.LocalSizeY;
    Grid.FirstElement = Window.FirstElement;
    auto Output = Window.Payload;
    if (Pipeline.CheckpointWords)
    {
        Grid.Info.Writable = std::min(
            Grid.Info.Writable,
            Window.FirstElement + Output.Bytes / 4);
    }
    Checkpoints Saves;
    auto Prepare = Saves.Prepare(Pipeline, Bindings, Output, Grid.Info);
    if (Prepare != VK_SUCCESS)
    {
        return Prepare;
    }
    UINT Invocations = Pipeline.LocalSizeX * Grid.LocalHeight *
        Pipeline.LocalSizeZ;
    UINT Threads = Pipeline.GroupPhases && !Pipeline.CheckpointWords ?
        Pipeline.SubgroupWorkers : Invocations * Pipeline.StreamParts;
    ComputeInput<Api> Inputs[StorageSlots];
    for (UINT N = 0; N < Pipeline.InputCount; ++N)
    {
        auto Status = Inputs[N].Create(
            Device.Get(),
            Context,
            Bindings.Inputs[N],
            Pipeline.Inputs[N]);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
    }
    ComPtr<BufferType> Push;
    if (Bindings.Push)
    {
        if (FAILED(Constants<Api>(Device.Get(), Workspace.Push,
            PushBytes, Push)))
        {
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        Workspace.Push.Update<PushBytes>(Context, Push.Get(), Bindings.Push);
    }
    UINT64 Groups = static_cast<UINT64>(X) * Y * Z;
    UINT BatchSize = BatchInvocations / (Invocations * Pipeline.StreamParts);
    Storage<Api> Target;
    if (Pipeline.Storage)
    {
        VkResult Result = Target.Create(
            Native, Device.Get(), Context, Output, Grid, Pipeline, Window);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    // Only independent single-window local results have no host decision
    // between the scatter and its consumer. Use the ordinary counter for
    // synchronous draws, or lend it to an empty batch under memory pressure.
    bool Queue = Window.Result && Pipeline.PointBound && !Window.Multiple;
    auto Pending = Workspace.Pending;
    auto& Counters = Workspace.Counters;
    if (Queue && Pending < ARRAYSIZE(Counters))
    {
        auto& Slot = Counters[Pending].Query;
        if (!Slot)
        {
            ComPtr<typename Api::Query> Extra;
            if (SUCCEEDED(Api::CreateCounter(Device.Get(), &Extra)))
            {
                Slot = Extra;
            }
        }
        if (Slot)
        {
            Query = static_cast<typename Api::Query*>(Slot.Get());
        }
    }
    if (Pending &&
        Query == Native.Statistics.Get() &&
        (Queue || Counters[0].Query == Native.Statistics))
    {
        if (Complete(Native) != VK_SUCCESS)
        {
            Context->ClearState();
            return VK_ERROR_DEVICE_LOST;
        }
        if (Queue)
        {
            Query = static_cast<typename Api::Query*>(Counters[0].Query.Get());
        }
    }
    UINT ElementBytes = 4 / Pipeline.Lanes;
    // Rasterize consecutive slices in primitive order. The estimate only
    // selects the first draw width. The last slice still emits a sentinel
    // if more draws are necessary, even with repeated stores to one word.
    UINT Streams = 1;
    if (Pipeline.ScatterLimit && LaneStreams(Pipeline))
    {
        // Issue a second slice only for dense resident output. The final
        // slice still emits a continuation flag if the estimate is low.
        if (Window.Result && Groups <= Grid.Words / Threads)
        {
            auto Capacity = Groups * Threads * Pipeline.ScatterLimit;
            if (Grid.Words > Capacity && Grid.Words <= 2 * Capacity)
            {
                Streams = 2;
                BatchSize = std::max(1u, BatchSize / Streams);
                Trace("Point slices=%u elements=%u limit=%u",
                    Streams, Grid.Words, Pipeline.ScatterLimit);
            }
        }
        Grid.LocalWidthOrStreams = Streams;
    }
    else if (Pipeline.ScatterLimit && GroupStreams(Pipeline))
    {
        auto Words = static_cast<UINT>((Grid.Words - 1) / Groups) + 1;
        auto Limit = Pipeline.ScatterLimit;
        // Do not speculate on a large, sparsely written view or on a
        // serial batch. For short streams retain the ordinary continuation.
        if ((Pipeline.PartitionJournal && Grid.Info.Scalars.Words[4]) ||
            (!Pipeline.OrderedBatch &&
                Words > 2 * Limit &&
                Words <= 4 * Invocations))
        {
            constexpr UINT MaxStreams = 16;
            Streams = std::min(MaxStreams, 1 + (Words - 1) / Limit);
        }
        Grid.LocalWidthOrStreams = Streams;
        BatchSize = std::max(1u, BatchSize / Streams);
    }
    UINT Pass = 0;
    for (;;)
    {
        if (Pipeline.ScatterLimit && !Pipeline.PointBound)
        {
            UINT Column = Grid.Words % Grid.Width;
            UINT Row = Grid.Words / Grid.Width;
            typename Api::Box Flag = { Column, Row, 0, Column + 1, Row + 1, 1 };
            UINT Zero = 0;
            Context->UpdateSubresource(Target.Texture.Get(), 0, &Flag,
                &Zero, sizeof(Zero), 0);
        }
        if (Pipeline.CheckpointWords)
        {
            Context->CopyResource(Target.Snapshot.Get(), Target.Texture.Get());
            Context->GSSetShaderResources(CheckpointSlot, 1,
                Target.Read.GetAddressOf());
        }
        if (Pipeline.Storage)
        {
            Api::Viewport(Context, Grid.Width, Grid.Height);
            Context->OMSetRenderTargets(1, Target.Target.GetAddressOf(),
                nullptr);
        }
        Context->IASetInputLayout(nullptr);
        Context->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
        Api::Bind(Context, Pipeline.Shader.Get(),
            Pipeline.Geometry.Get(), Pipeline.PixelShader.Get());
        // A scatter's pass-through VS consumes only vertex and instance
        // IDs. Bind the grid, uniforms and push data to the worker alone.
        BufferType* Constants[PushSlot + 1] = {};
        Constants[0] = GridBuffer;
        for (UINT N = 0; N < Pipeline.UniformCount; ++N)
        {
            Constants[FirstUniform + N] = static_cast<BufferType*>(
                Bindings.Uniforms[N].Get());
        }
        Constants[PushSlot] = Push.Get();
        UINT Slots = Push ? PushSlot + 1 : FirstUniform + Pipeline.UniformCount;
        if (Pipeline.Geometry)
        {
            Context->GSSetConstantBuffers(0, Slots, Constants);
        }
        else
        {
            Context->VSSetConstantBuffers(0, Slots, Constants);
        }
        auto BindView = [&](UINT Slot, ViewType* View)
        {
            if (Pipeline.Geometry)
            {
                Context->GSSetShaderResources(Slot, 1, &View);
            }
            else
            {
                Context->VSSetShaderResources(Slot, 1, &View);
            }
        };
        if (Pipeline.InputCount)
        {
            ViewType* Views[StorageSlots] = {};
            for (UINT N = 0; N < Pipeline.InputCount; ++N)
            {
                Views[N] = Inputs[N].Views[0].Get();
                for (UINT Page = 1; Page < Inputs[N].Count; ++Page)
                {
                    BindView(PageSlot(N, Page), Inputs[N].Views[Page].Get());
                }
            }
            if (Pipeline.Geometry)
            {
                Context->GSSetShaderResources(0, Pipeline.InputCount, Views);
            }
            else
            {
                Context->VSSetShaderResources(0, Pipeline.InputCount, Views);
            }
        }
        for (UINT N = 0; N < Pipeline.SampleCount; ++N)
        {
            BindView(FirstTexture + N,
                static_cast<ViewType*>(Bindings.Textures[N].Get()));
        }
        if (Bindings.PointStates)
        {
            BindView(PointSlot,
                static_cast<ViewType*>(Bindings.PointStates.Get()));
        }
        for (UINT N = 0; N < Pipeline.SamplerCount; ++N)
        {
            auto State = static_cast<typename Api::Sampler*>(
                Bindings.Samplers[N].Get());
            if (Pipeline.Geometry)
            {
                Context->GSSetSamplers(N, 1, &State);
            }
            else
            {
                Context->VSSetSamplers(N, 1, &State);
            }
        }
        UINT64 Draws = 0;
        Api::Begin(Context, Query);
        UINT Steps = Pipeline.CheckpointWords ? Checkpoints::Interval : 1;
        for (UINT64 First = 0; First < Groups;)
        {
            UINT64 Remaining = Groups - First;
            UINT Count = Remaining < BatchSize ?
                static_cast<UINT>(Remaining) : BatchSize;
            Grid.FirstX = static_cast<UINT>(First % X);
            Grid.FirstY = static_cast<UINT>((First / X) % Y);
            Grid.FirstZ = static_cast<UINT>(First / X / Y);
            Grid.Instances = Count;
            Workspace.Grid.Update<sizeof(Grid)>(Context, GridBuffer, &Grid);
            Context->DrawInstanced(Threads * Streams, Count, 0, 0);
            ++Draws;
            First += Count;
            if (First == Groups && Pipeline.CheckpointWords &&
                ++Pass % Steps != 0)
            {
                ViewType* Empty = nullptr;
                Context->GSSetShaderResources(CheckpointSlot, 1, &Empty);
                Context->OMSetRenderTargets(0, nullptr, nullptr);
                Context->CopyResource(Target.Snapshot.Get(),
                    Target.Texture.Get());
                Context->GSSetShaderResources(CheckpointSlot, 1,
                    Target.Read.GetAddressOf());
                Context->OMSetRenderTargets(1, Target.Target.GetAddressOf(),
                    nullptr);
                First = 0;
            }
        }
        UINT64 Expected = Groups * Threads * Streams * Steps;
        if (Queue)
        {
            Api::End(Context, Query);
            auto Slot = Workspace.Pending++;
            auto& Counter = Workspace.Counters[Slot];
            Counter.Query = Query;
            Counter.Invocations = Expected;
            Counter.Bound = Pipeline.PointBound;
            Trace(
                "DrawInstanced groups=%u,%u,%u expected=%llu "
                "pending=%u bound=%u draws=%llu",
                X,
                Y,
                Z,
                Expected,
                Slot,
                Counter.Bound,
                Draws);
            Context->OMSetRenderTargets(0, nullptr, nullptr);
            CollectTarget<Api>(
                Native,
                Context,
                Pipeline.Lanes,
                Target.Read.Get(),
                Target.Stream.Get(),
                Window);
            return VK_SUCCESS;
        }
        Context->ClearState();
        // Submit the staging copy with the statistics query, rather than
        // waiting for the draw before scheduling the transfer.
        if (Target.Staging)
        {
            if (Window.Result)
            {
                typename Api::Box Flag = {};
                Flag.left = Grid.Words % Grid.Width;
                Flag.top = Grid.Words / Grid.Width;
                Flag.right = Flag.left + 1;
                Flag.bottom = Flag.top + 1;
                Flag.back = 1;
                Context->CopySubresourceRegion(Target.Staging.Get(), 0,
                    0, 0, 0, Target.Texture.Get(), 0, &Flag);
            }
            else
            {
                Context->CopyResource(
                    Target.Staging.Get(), Target.Texture.Get());
            }
        }
        typename Api::Statistics Actual = {};
        auto Status = Api::Finish(
            Native, Query, Actual, Target.Staging != nullptr);
        Trace("DrawInstanced groups=%u,%u,%u expected=%llu VSInvocations=%llu "
            "PSInvocations=%llu draws=%llu", X, Y, Z, Expected,
            Actual.VSInvocations, Actual.PSInvocations, Draws);
        if (Status != VK_SUCCESS || Actual.VSInvocations != Expected ||
            (Pipeline.Geometry && Actual.GSInvocations != Expected))
        {
            return VK_ERROR_DEVICE_LOST;
        }
        if (!Pipeline.Storage)
        {
            return VK_SUCCESS;
        }
        if (Window.Result && !Target.Staging)
        {
            CollectTarget<Api>(Native, Context, Pipeline.Lanes,
                Target.Read.Get(), Target.Stream.Get(), Window);
            return VK_SUCCESS;
        }
        if (Complete(Native, true) != VK_SUCCESS)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        typename Api::Mapping Map = {};
        if (FAILED(Api::Map(Context, Target.Staging.Get(), &Map)))
        {
            return VK_ERROR_DEVICE_LOST;
        }
        auto Data = static_cast<uint8_t*>(Map.pData);
        if (Pipeline.ScatterLimit)
        {
            UINT More = 0;
            if (!Pipeline.PointBound)
            {
                auto Flag = Window.Result ? Data : Data +
                    (Grid.Words / Grid.Width) * Map.RowPitch +
                    (Grid.Words % Grid.Width) * ElementBytes;
                More = *Flag;
            }
            Trace("%s scatter GSInvocations=%llu points=%llu skip=%u "
                "more=%u", Backend.Name, Actual.GSInvocations,
                Actual.GSPrimitives, Grid.Skip, More);
            if (More)
            {
                Api::Unmap(Context, Target.Staging.Get());
                if (Pipeline.CheckpointWords || Grid.Skip >= 65536)
                {
                    return VK_ERROR_DEVICE_LOST;
                }
                Grid.Skip += Streams * Pipeline.ScatterLimit;
                if (Streams > 1)
                {
                    Streams = 1;
                    Grid.LocalWidthOrStreams = Streams;
                }
                continue;
            }
        }
        if (Pipeline.CheckpointWords)
        {
            auto Result = Saves.Poll(Data, Grid.Width, Map.RowPitch, Pass);
            if (Result != VK_SUCCESS)
            {
                Api::Unmap(Context, Target.Staging.Get());
                if (Result == VK_NOT_READY)
                {
                    continue;
                }
                return Result;
            }
        }
        if (Window.Result)
        {
            Api::Unmap(Context, Target.Staging.Get());
            CollectTarget<Api>(Native, Context, Pipeline.Lanes,
                Target.Read.Get(), Target.Stream.Get(), Window);
            return VK_SUCCESS;
        }
        auto const& Payload = Window.Payload;
        UINT Pitch = Grid.Width * ElementBytes;
        for (UINT Offset = 0; Offset < Payload.Bytes; Offset += Pitch)
        {
            UINT Bytes = Payload.Bytes - Offset;
            ::memcpy(Payload.Data + Offset, Data,
                Bytes < Pitch ? Bytes : Pitch);
            Data += Map.RowPitch;
        }
        Api::Unmap(Context, Target.Staging.Get());
        Trace("%s point readback bytes=%u", Backend.Name, Payload.Bytes);
        return VK_SUCCESS;
    }
}
