/*
 * PROJECT:    Yukari
 * FILE:       Compute.cpp
 * PURPOSE:    Independent invocations with optional GPU point scatter
 *
 * LICENSE:    The MIT License
 */

#include "Scatter.h"
#include "Checkpoints.h"
#include "Queries.h"
#include <d3d10.h>
#include <cstring>
#include <string>

namespace
{
    using Yukari::ComPtr;

    struct GridConstants
    {
        Yukari::DispatchInfo Info;
        UINT GroupWidth;
        UINT FirstX;
        UINT FirstY;
        UINT LocalWidth;
        UINT LocalHeight;
        UINT Width;
        UINT Height;
        UINT Words;
        UINT GroupHeight;
        UINT FirstZ;
        UINT Skip;
        UINT Instances;
        Yukari::DispatchOrigin Base;
        UINT Padding;
    };

    static_assert(offsetof(GridConstants, Base) ==
        sizeof(Yukari::DispatchInfo) + 3 * 16);
    static_assert(sizeof(GridConstants) == sizeof(Yukari::DispatchInfo) + 64);

    bool MakeVertexEntry(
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
    uint word = YukariByte >> 2;
    float2 center = float2(word % Width, word / Width) + 0.5f;
    float2 xy = center * float2(2.0f / Width, -2.0f / Height) + float2(-1, 1);
    bool valid = Instance < YukariInstances && word < YukariWritable;
    Result.Position = float4(valid ? xy : float2(2, 2), 0.5f, 1.0f);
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

    VkResult WaitForQuery(
        _In_ ID3D10Device* Device,
        _In_ ID3D10Query* Query,
        _Out_writes_bytes_(Size) void* Data,
        _In_ UINT Size)
    {
        Device->Flush();
        Yukari::CompletionWait Wait;
        do
        {
            HRESULT Result = Query->GetData(
                Data,
                Size,
                D3D10_ASYNC_GETDATA_DONOTFLUSH);
            if (Result == S_OK)
            {
                return VK_SUCCESS;
            }
            if (FAILED(Result))
            {
                break;
            }
        } while (Wait.Continue(Device));
        return VK_ERROR_DEVICE_LOST;
    }

    struct Storage
    {
        ComPtr<ID3D10Texture2D> Texture;
        ComPtr<ID3D10RenderTargetView> Target;
        ComPtr<ID3D10Texture2D> Staging;
        ComPtr<ID3D10Texture2D> Snapshot;
        ComPtr<ID3D10ShaderResourceView> Read;

        VkResult Create(
            _In_ ID3D10Device* Device,
            Yukari::StorageSpan const& Output,
            GridConstants& Grid,
            VkPipeline_T const& Pipeline)
        {
            UINT ElementBytes = 4 / Pipeline.Lanes;
            Grid.Words = Output.Bytes / ElementBytes;
            UINT Elements = Grid.Words + (Pipeline.ScatterLimit ? 1 : 0);
            Grid.Width = Elements < 8192 ? Elements : 8192;
            Grid.Height = (Elements + Grid.Width - 1) / Grid.Width;
            if (Grid.Height > 8192)
            {
                return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
            D3D10_TEXTURE2D_DESC Info = {};
            Info.Width = Grid.Width;
            Info.Height = Grid.Height;
            Info.MipLevels = 1;
            Info.ArraySize = 1;
            Info.Format = Pipeline.Lanes == 1 ? DXGI_FORMAT_R32_UINT :
                Pipeline.Lanes == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R8_UINT;
            Info.SampleDesc.Count = 1;
            Info.BindFlags = D3D10_BIND_RENDER_TARGET;
            HRESULT Result = Device->CreateTexture2D(&Info, nullptr,
                &this->Texture);
            if (SUCCEEDED(Result))
            {
                Result = Device->CreateRenderTargetView(this->Texture.Get(),
                    nullptr, &this->Target);
            }
            if (SUCCEEDED(Result))
            {
                if (Pipeline.CheckpointWords)
                {
                    Info.BindFlags = D3D10_BIND_SHADER_RESOURCE;
                    if (FAILED(Device->CreateTexture2D(&Info, nullptr,
                        &this->Snapshot)) || FAILED(Device->
                            CreateShaderResourceView(this->Snapshot.Get(),
                                nullptr, &this->Read)))
                    {
                        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
                    }
                }
                Info.Usage = D3D10_USAGE_STAGING;
                Info.BindFlags = 0;
                Info.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
                Result = Device->CreateTexture2D(&Info, nullptr,
                    &this->Staging);
            }
            if (FAILED(Result))
            {
                Yukari::Trace("D3D10 storage creation failed: 0x%08lX",
                    Result);
                return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
            // Preserve inactive words. Never upload beyond a partial last row.
            UINT Rows = Grid.Words / Grid.Width;
            UINT Tail = Grid.Words % Grid.Width;
            UINT Pitch = Grid.Width * ElementBytes;
            if (Rows)
            {
                D3D10_BOX Box = { 0, 0, 0, Grid.Width, Rows, 1 };
                Device->UpdateSubresource(this->Texture.Get(), 0, &Box,
                    Output.Data, Pitch, 0);
            }
            if (Tail)
            {
                D3D10_BOX Box = { 0, Rows, 0, Tail, Rows + 1, 1 };
                Device->UpdateSubresource(this->Texture.Get(), 0, &Box,
                    Output.Data + Rows * Pitch, Tail * ElementBytes, 0);
            }
            return VK_SUCCESS;
        }
    };
}

VkResult Yukari::CreateComputeShader(
    ComputeCompiler const& Compiler,
    _In_reads_bytes_(Length) char const* Source,
    _In_ size_t Length,
    VkPipeline_T& Pipeline)
{
    auto const& Native = Compiler.Device->Native;
    auto Device = static_cast<ID3D10Device*>(Native.Commands.Get());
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
        ComPtr<ID3D10GeometryShader> Object;
        if (FAILED(Device->CreateGeometryShader(Geometry->GetBufferPointer(),
            Geometry->GetBufferSize(), &Object)))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        Pipeline.Geometry = Object;
        VertexSource = "uint2 YukariInvoke(uint v : SV_VertexID, "
            "uint i : SV_InstanceID) : TEXCOORD0 { return uint2(v, i); }";
    }
    else if (!::MakeVertexEntry(Pipeline, VertexSource))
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
    ComPtr<ID3D10VertexShader> Shader;
    HRESULT Result = Device->CreateVertexShader(Code->GetBufferPointer(),
        Code->GetBufferSize(), &Shader);
    if (FAILED(Result))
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
        ComPtr<ID3D10PixelShader> Ps;
        Result = Device->CreatePixelShader(Pass->GetBufferPointer(),
            Pass->GetBufferSize(), &Ps);
        if (FAILED(Result))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        Pipeline.PixelShader = Ps;
    }
    D3D10_BUFFER_DESC Description = {};
    Description.ByteWidth = sizeof(GridConstants);
    Description.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
    ComPtr<ID3D10Buffer> Constants;
    if (FAILED(Device->CreateBuffer(&Description, nullptr, &Constants)))
    {
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    Pipeline.Parameters = Constants;
    Pipeline.Shader = Shader;
    Trace("Compute profile=vs_4_0 verified local=%u,%u,%u storage=%u "
        "scatter=%u phases=%u", Pipeline.LocalSizeX, Pipeline.LocalSizeY,
        Pipeline.LocalSizeZ, Pipeline.Storage ? 1u : 0u,
        Pipeline.Geometry ? 1u : 0u, Pipeline.GroupPhases ? 1u : 0u);
    return VK_SUCCESS;
}

VkResult Yukari::Dispatch(
    NativeDevice const& Native,
    VkPipeline_T const& Pipeline,
    ComputeBindings const& Bindings,
    _In_ uint32_t X,
    _In_ uint32_t Y,
    _In_ uint32_t Z)
{
    auto Device = static_cast<ID3D10Device*>(Native.Commands.Get());
    auto Query = static_cast<ID3D10Query*>(Native.Statistics.Get());
    auto Constants = static_cast<ID3D10Buffer*>(Pipeline.Parameters.Get());
    auto Shader = static_cast<ID3D10VertexShader*>(Pipeline.Shader.Get());
    GridConstants Grid = {};
    Grid.Info = Bindings.Info;
    Grid.GroupWidth = X;
    Grid.GroupHeight = Y;
    Grid.Base = Bindings.Base;
    Grid.LocalWidth = Pipeline.LocalSizeX;
    Grid.LocalHeight = Pipeline.LocalSizeY;
    auto Output = Bindings.Output;
    Checkpoints Saves;
    auto Prepare = Saves.Prepare(Pipeline, Bindings, Output, Grid.Info);
    if (Prepare != VK_SUCCESS)
    {
        return Prepare;
    }
    UINT Invocations = Grid.LocalWidth * Grid.LocalHeight * Pipeline.LocalSizeZ;
    UINT Threads = Pipeline.GroupPhases && !Pipeline.CheckpointWords ?
        1 : Invocations;
    ComPtr<ID3D10ShaderResourceView> Inputs[StorageSlots];
    for (UINT N = 0; N < Pipeline.InputCount; ++N)
    {
        D3D10_BUFFER_DESC Info = {};
        Info.ByteWidth = Bindings.Inputs[N].Bytes;
        Info.BindFlags = D3D10_BIND_SHADER_RESOURCE;
        Info.Usage = D3D10_USAGE_IMMUTABLE;
        D3D10_SUBRESOURCE_DATA Data = {};
        Data.pSysMem = Bindings.Inputs[N].Data;
        ComPtr<ID3D10Buffer> Buffer;
        D3D10_SHADER_RESOURCE_VIEW_DESC View = {};
        bool Half = Pipeline.Inputs[N].Half;
        View.Format = Half ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
        View.ViewDimension = D3D10_SRV_DIMENSION_BUFFER;
        View.Buffer.ElementWidth = Info.ByteWidth / (Half ? 2 : 4);
        if (FAILED(Device->CreateBuffer(&Info, &Data, &Buffer)) ||
            FAILED(Device->CreateShaderResourceView(Buffer.Get(), &View,
                &Inputs[N])))
        {
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
    }
    ComPtr<ID3D10Buffer> Push;
    if (Bindings.Push)
    {
        D3D10_BUFFER_DESC Info = {};
        Info.ByteWidth = PushBytes;
        Info.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
        D3D10_SUBRESOURCE_DATA Data = {};
        Data.pSysMem = Bindings.Push;
        if (FAILED(Device->CreateBuffer(&Info, &Data, &Push)))
        {
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
    }
    UINT64 Groups = static_cast<UINT64>(X) * Y * Z;
    UINT BatchSize = BatchInvocations / Invocations;
    Storage Target;
    if (Pipeline.Storage)
    {
        VkResult Result = Target.Create(Device, Output, Grid, Pipeline);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    UINT ElementBytes = 4 / Pipeline.Lanes;
    UINT Pass = 0;
    for (;;)
    {
        if (Pipeline.ScatterLimit)
        {
            UINT Column = Grid.Words % Grid.Width;
            UINT Row = Grid.Words / Grid.Width;
            D3D10_BOX Flag = { Column, Row, 0, Column + 1, Row + 1, 1 };
            UINT Zero = 0;
            Device->UpdateSubresource(Target.Texture.Get(), 0, &Flag,
                &Zero, sizeof(Zero), 0);
        }
        if (Pipeline.CheckpointWords)
        {
            Device->CopyResource(Target.Snapshot.Get(), Target.Texture.Get());
            Device->GSSetShaderResources(CheckpointSlot, 1,
                Target.Read.GetAddressOf());
        }
        if (Pipeline.Storage)
        {
            D3D10_VIEWPORT View = { 0, 0, Grid.Width, Grid.Height, 0, 1 };
            Device->RSSetViewports(1, &View);
            Device->OMSetRenderTargets(1, Target.Target.GetAddressOf(), nullptr);
        }
        Device->IASetInputLayout(nullptr);
        Device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
        Device->VSSetShader(Shader);
        Device->VSSetConstantBuffers(0, 1, &Constants);
        Device->VSSetConstantBuffers(PushSlot, 1, Push.GetAddressOf());
        for (UINT N = 0; N < Pipeline.UniformCount; ++N)
        {
            auto Buffer = static_cast<ID3D10Buffer*>(Bindings.Uniforms[N].Get());
            Device->VSSetConstantBuffers(FirstUniform + N, 1, &Buffer);
            if (Pipeline.Geometry)
            {
                Device->GSSetConstantBuffers(FirstUniform + N, 1, &Buffer);
            }
        }
        Device->GSSetShader(static_cast<ID3D10GeometryShader*>(
            Pipeline.Geometry.Get()));
        if (Pipeline.Geometry)
        {
            Device->GSSetConstantBuffers(0, 1, &Constants);
            Device->GSSetConstantBuffers(PushSlot, 1, Push.GetAddressOf());
        }
        for (UINT N = 0; N < Pipeline.InputCount; ++N)
        {
            if (Pipeline.Geometry)
            {
                Device->GSSetShaderResources(N, 1, Inputs[N].GetAddressOf());
            }
            else
            {
                Device->VSSetShaderResources(N, 1, Inputs[N].GetAddressOf());
            }
        }
        for (UINT N = 0; N < Pipeline.SampleCount; ++N)
        {
            auto View = static_cast<ID3D10ShaderResourceView*>(
                Bindings.Textures[N].Get());
            if (Pipeline.Geometry)
            {
                Device->GSSetShaderResources(FirstTexture + N, 1, &View);
            }
            else
            {
                Device->VSSetShaderResources(FirstTexture + N, 1, &View);
            }
        }
        if (Bindings.PointStates)
        {
            auto View = static_cast<ID3D10ShaderResourceView*>(
                Bindings.PointStates.Get());
            if (Pipeline.Geometry)
            {
                Device->GSSetShaderResources(PointSlot, 1, &View);
            }
            else
            {
                Device->VSSetShaderResources(PointSlot, 1, &View);
            }
        }
        for (UINT N = 0; N < Pipeline.SamplerCount; ++N)
        {
            auto State = static_cast<ID3D10SamplerState*>(
                Bindings.Samplers[N].Get());
            if (Pipeline.Geometry)
            {
                Device->GSSetSamplers(N, 1, &State);
            }
            else
            {
                Device->VSSetSamplers(N, 1, &State);
            }
        }
        Device->PSSetShader(static_cast<ID3D10PixelShader*>(
            Pipeline.PixelShader.Get()));
        UINT64 Draws = 0;
        Query->Begin();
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
            Device->UpdateSubresource(Constants, 0, nullptr, &Grid, 0, 0);
            Device->DrawInstanced(Threads, Count, 0, 0);
            ++Draws;
            First += Count;
            if (First == Groups && Pipeline.CheckpointWords &&
                ++Pass % Steps != 0)
            {
                ID3D10ShaderResourceView* Empty = nullptr;
                Device->GSSetShaderResources(CheckpointSlot, 1, &Empty);
                Device->OMSetRenderTargets(0, nullptr, nullptr);
                Device->CopyResource(Target.Snapshot.Get(),
                    Target.Texture.Get());
                Device->GSSetShaderResources(CheckpointSlot, 1,
                    Target.Read.GetAddressOf());
                Device->OMSetRenderTargets(1, Target.Target.GetAddressOf(),
                    nullptr);
                First = 0;
            }
        }
        Query->End();
        Device->ClearState();
        D3D10_QUERY_DATA_PIPELINE_STATISTICS Actual = {};
        auto Status = ::WaitForQuery(Device, Query, &Actual, sizeof(Actual));
        UINT64 Expected = Groups * Threads * Steps;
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
        Device->CopyResource(Target.Staging.Get(), Target.Texture.Get());
        if (Complete(Native) != VK_SUCCESS)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        D3D10_MAPPED_TEXTURE2D Map = {};
        if (FAILED(Target.Staging->Map(0, D3D10_MAP_READ,
            D3D10_MAP_FLAG_DO_NOT_WAIT, &Map)))
        {
            return VK_ERROR_DEVICE_LOST;
        }
        auto Data = static_cast<uint8_t*>(Map.pData);
        if (Pipeline.ScatterLimit)
        {
            auto Flag = Data + (Grid.Words / Grid.Width) * Map.RowPitch +
                (Grid.Words % Grid.Width) * ElementBytes;
            Trace("D3D10 scatter GSInvocations=%llu points=%llu skip=%u "
                "more=%u", Actual.GSInvocations, Actual.GSPrimitives,
                Grid.Skip, *Flag);
            if (*Flag)
            {
                Target.Staging->Unmap(0);
                if (Pipeline.CheckpointWords || Grid.Skip >= 65536)
                {
                    return VK_ERROR_DEVICE_LOST;
                }
                Grid.Skip += Pipeline.ScatterLimit;
                continue;
            }
        }
        if (Pipeline.CheckpointWords)
        {
            auto Result = Saves.Poll(Data, Grid.Width, Map.RowPitch, Pass);
            if (Result != VK_SUCCESS)
            {
                Target.Staging->Unmap(0);
                if (Result == VK_NOT_READY)
                {
                    continue;
                }
                return Result;
            }
        }
        auto const& Payload = Bindings.Output;
        UINT Pitch = Grid.Width * ElementBytes;
        for (UINT Offset = 0; Offset < Payload.Bytes; Offset += Pitch)
        {
            UINT Bytes = Payload.Bytes - Offset;
            ::memcpy(Payload.Data + Offset, Data,
                Bytes < Pitch ? Bytes : Pitch);
            Data += Map.RowPitch;
        }
        Target.Staging->Unmap(0);
        Trace("D3D10 point readback bytes=%u", Payload.Bytes);
        return VK_SUCCESS;
    }
}

VkResult Yukari::CollectSamples(NativeDevice const& Native, uint64_t& Total)
{
    auto Device = static_cast<ID3D10Device*>(Native.Commands.Get());
    auto Query = static_cast<ID3D10Query*>(Native.Occlusion.Get());
    Query->End();
    uint64_t Samples = 0;
    auto Result = ::WaitForQuery(Device, Query, &Samples, sizeof(Samples));
    if (Result == VK_SUCCESS)
    {
        Total += Samples;
        Trace("D3D10 occlusion samples=%llu", Samples);
    }
    return Result;
}

VkResult Yukari::ReadTimestamp(NativeDevice const& Native, uint64_t& Ticks)
{
    auto Device = static_cast<ID3D10Device*>(Native.Commands.Get());
    ComPtr<ID3D10Query> Query;
    D3D10_QUERY_DESC Info = { D3D10_QUERY_TIMESTAMP, 0 };
    if (FAILED(Device->CreateQuery(&Info, Query.GetAddressOf())))
    {
        return VK_ERROR_DEVICE_LOST;
    }
    Query->End();
    return ::WaitForQuery(Device, Query.Get(), &Ticks, sizeof(Ticks));
}

VkResult Yukari::Complete(NativeDevice const& Native)
{
    auto Device = static_cast<ID3D10Device*>(Native.Commands.Get());
    auto Event = static_cast<ID3D10Query*>(Native.Event.Get());
    Event->End();
    BOOL Finished = FALSE;
    if (::WaitForQuery(Device, Event, &Finished, sizeof(Finished)) !=
        VK_SUCCESS || !Finished)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    Trace("D3D10_QUERY_EVENT complete");
    return VK_SUCCESS;
}
