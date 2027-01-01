/*
 * PROJECT:    Yukari
 * FILE:       Compute.cpp
 * PURPOSE:    Direct3D 10 point computation and query completion
 *
 * LICENSE:    The MIT License
 */

#include "PointCompute.h"
#include "Queries.h"
#include <d3d10.h>

namespace
{
    VkResult WaitForQuery(
        _In_ ID3D10Device* Device,
        _In_ ID3D10Query* Query,
        _Out_writes_bytes_(Size) void* Data,
        _In_ UINT Size,
        bool Submitted = false)
    {
        if (!Submitted)
        {
            Device->Flush();
        }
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

    struct PointApi
    {
        using Device = ID3D10Device;
        using Context = ID3D10Device;
        using Query = ID3D10Query;
        using Statistics = D3D10_QUERY_DATA_PIPELINE_STATISTICS;
        using Vertex = ID3D10VertexShader;
        using Geometry = ID3D10GeometryShader;
        using Pixel = ID3D10PixelShader;
        using Buffer = ID3D10Buffer;
        using Texture = ID3D10Texture2D;
        using Target = ID3D10RenderTargetView;
        using View = ID3D10ShaderResourceView;
        using Sampler = ID3D10SamplerState;
        using BufferDesc = D3D10_BUFFER_DESC;
        using TextureDesc = D3D10_TEXTURE2D_DESC;
        using ViewDesc = D3D10_SHADER_RESOURCE_VIEW_DESC;
        using InitialData = D3D10_SUBRESOURCE_DATA;
        using Box = D3D10_BOX;
        using Mapping = D3D10_MAPPED_TEXTURE2D;
        static constexpr auto BufferView = D3D10_SRV_DIMENSION_BUFFER;
        static constexpr auto Resource = D3D10_BIND_SHADER_RESOURCE;
        static constexpr auto RenderTarget = D3D10_BIND_RENDER_TARGET;
        static constexpr auto Constant = D3D10_BIND_CONSTANT_BUFFER;
        static constexpr auto StreamOutput = D3D10_BIND_STREAM_OUTPUT;
        static constexpr auto Immutable = D3D10_USAGE_IMMUTABLE;
        static constexpr auto Staging = D3D10_USAGE_STAGING;
        static constexpr auto Read = D3D10_CPU_ACCESS_READ;

        static HRESULT CreateVertex(Device* Object, ID3DBlob* Code,
            Vertex** Shader)
        {
            return Object->CreateVertexShader(Code->GetBufferPointer(),
                Code->GetBufferSize(), Shader);
        }

        static HRESULT CreateGeometry(Device* Object, ID3DBlob* Code,
            Geometry** Shader)
        {
            return Object->CreateGeometryShader(Code->GetBufferPointer(),
                Code->GetBufferSize(), Shader);
        }

        static HRESULT CreatePixel(Device* Object, ID3DBlob* Code,
            Pixel** Shader)
        {
            return Object->CreatePixelShader(Code->GetBufferPointer(),
                Code->GetBufferSize(), Shader);
        }

        static HRESULT CreateStream(
            Device* Object,
            ID3DBlob* Code,
            Geometry** Shader)
        {
            D3D10_SO_DECLARATION_ENTRY Entry = {};
            Entry.SemanticName = "TEXCOORD";
            Entry.ComponentCount = 4;
            return Object->CreateGeometryShaderWithStreamOutput(
                Code->GetBufferPointer(),
                Code->GetBufferSize(),
                &Entry,
                1,
                16,
                Shader);
        }

        static void Bind(
            Context* Commands,
            IUnknown* Vs,
            IUnknown* Gs,
            IUnknown* Ps)
        {
            Commands->VSSetShader(static_cast<Vertex*>(Vs));
            Commands->GSSetShader(static_cast<Geometry*>(Gs));
            Commands->PSSetShader(static_cast<Pixel*>(Ps));
        }

        static void Viewport(Context* Commands, UINT Width, UINT Height)
        {
            D3D10_VIEWPORT Region = { 0, 0, Width, Height, 0, 1 };
            Commands->RSSetViewports(1, &Region);
        }

        static HRESULT CreateCounter(
            _In_ Device* Object,
            _Out_ Query** Counter)
        {
            D3D10_QUERY_DESC Info = {};
            Info.Query = D3D10_QUERY_PIPELINE_STATISTICS;
            return Object->CreateQuery(&Info, Counter);
        }

        static void Begin(Context*, Query* Counter)
        {
            Counter->Begin();
        }

        static void End(
            _In_ Context* Commands,
            _In_ Query* Counter)
        {
            UNREFERENCED_PARAMETER(Commands);
            Counter->End();
        }

        static VkResult ReadCounter(
            Yukari::NativeDevice const& Native,
            _In_ Query* Counter,
            Statistics& Actual)
        {
            return ::WaitForQuery(
                static_cast<Device*>(Native.Commands.Get()),
                Counter,
                &Actual,
                sizeof(Actual),
                true);
        }

        static VkResult Finish(
            Yukari::NativeDevice const& Native,
            Query* Counter,
            Statistics& Actual,
            bool StagingCopy)
        {
            if (StagingCopy)
            {
                static_cast<Query*>(Native.Event.Get())->End();
            }
            Counter->End();
            return ::WaitForQuery(static_cast<Device*>(Native.Commands.Get()),
                Counter, &Actual, sizeof(Actual));
        }

        static HRESULT Map(Context*, Texture* Source, Mapping* Data)
        {
            return Source->Map(0, D3D10_MAP_READ, D3D10_MAP_FLAG_DO_NOT_WAIT,
                Data);
        }

        static void Unmap(Context*, Texture* Source)
        {
            Source->Unmap(0);
        }
    };
}

VkResult Yukari::CreateComputeShader(
    ComputeCompiler const& Compiler,
    _In_reads_bytes_(Length) char const* Source,
    _In_ size_t Length,
    VkPipeline_T& Pipeline)
{
    return Points::Create<PointApi>(Compiler, Source, Length, Pipeline);
}

VkResult Yukari::DispatchWindow(
    NativeDevice const& Native,
    VkPipeline_T const& Pipeline,
    ComputeBindings const& Bindings,
    OutputWindow const& Window,
    _In_ uint32_t X,
    _In_ uint32_t Y,
    _In_ uint32_t Z)
{
    return Points::Dispatch<PointApi>(
        Native,
        Pipeline,
        Bindings,
        Window,
        X,
        Y,
        Z);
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

VkResult Yukari::Complete(
    NativeDevice const& Native,
    bool Submitted)
{
    auto Device = static_cast<ID3D10Device*>(Native.Commands.Get());
    auto Event = static_cast<ID3D10Query*>(Native.Event.Get());
    if (!Submitted)
    {
        Event->End();
    }
    BOOL Finished = FALSE;
    if (::WaitForQuery(Device, Event, &Finished, sizeof(Finished), Submitted) !=
        VK_SUCCESS || !Finished ||
        Points::Retire<PointApi>(Native) != VK_SUCCESS)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    Trace("D3D10_QUERY_EVENT complete");
    return VK_SUCCESS;
}
