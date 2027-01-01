/*
 * PROJECT:    Yukari
 * FILE:       Compute.cpp
 * PURPOSE:    DirectCompute and Direct3D 11 point computation
 *
 * LICENSE:    The MIT License
 */

#include "PointCompute.h"
#include "Queries.h"
#include <d3d11.h>
#include <cstring>
#include <string>

namespace
{
    using Yukari::ComPtr;

    UINT GroupStripes(VkPipeline_T const& Pipeline)
    {
        UINT Threads = Pipeline.LocalSizeX * Pipeline.LocalSizeY *
            Pipeline.LocalSizeZ;
        return Pipeline.Workers ?
            (Threads + Pipeline.Workers - 1) / Pipeline.Workers :
            Pipeline.SubgroupWorkers / Pipeline.SubgroupThreads;
    }

    struct GridConstants
    {
        Yukari::DispatchInfo Info;
        UINT Base[4];
    };

    static_assert(sizeof(GridConstants) == sizeof(Yukari::DispatchInfo) + 16);

    bool AddGroupBase(VkPipeline_T const& Pipeline, std::string& Source,
        bool NativeZ)
    {
        auto Entry = Source.find("[numthreads(");
        auto Signature = Pipeline.NativeGroups ?
            "void comp_main(bool YukariFirst)" : "void comp_main()";
        if (Entry == std::string::npos ||
            Source.find(Signature) == std::string::npos)
        {
            return false;
        }
        Source.erase(Entry);
        bool Serial = Pipeline.GroupPhases && !Pipeline.CheckpointWords;
        UINT Width = Serial ? Pipeline.SubgroupThreads : Pipeline.LocalSizeX;
        UINT Depth = NativeZ && !Serial ? Pipeline.LocalSizeZ : 1;
        UINT Height = Serial ? 1 :
            Pipeline.LocalSizeY * Pipeline.LocalSizeZ / Depth;
        auto Count = Width * Height * Depth;
        if (Pipeline.Workers)
        {
            Width = Pipeline.Workers;
            Height = Depth = 1;
        }
        Source += "[numthreads(" + std::to_string(Width) + ", " +
            std::to_string(Height) + ", " + std::to_string(Depth) +
            ")]\nvoid main(uint Worker : SV_GroupIndex, "
            "uint3 Group : SV_GroupID)\n{\n"
            "    uint Vertex = Worker;\n";
        // No shared variables, barriers or private globals. Split X only
        // for independent invocations. Execute one lane per worker so FXC
        // never has to unroll the entire entry point (X3531). Apply the
        // logical batch origin after recovering the original group index.
        if (Pipeline.Workers)
        {
            auto Stripes = std::to_string(::GroupStripes(Pipeline)) + "u";
            Source += "    Vertex += (Group.x % " + Stripes + ") * " +
                std::to_string(Width) + "u;\n    Group.x /= " + Stripes + ";\n";
            if (Count % Width)
            {
                Source += "    if (Vertex >= " + std::to_string(Count) +
                    "u) return;\n";
            }
        }
        else if (Pipeline.SubgroupWorkers > Pipeline.SubgroupThreads)
        {
            // Each physical group runs one complete subgroup. Recover
            // logical X before applying the command and dispatch origins.
            auto Stripes = std::to_string(Pipeline.SubgroupWorkers) + "u";
            Source += "    Vertex = Group.x % " + Stripes + ";\n"
                "    Group.x /= " + Stripes + ";\n";
        }
        Source += NativeZ ? "    Group += YukariBase.xwz;\n" :
            "    Group.x += YukariBase.x;\n"
            "    Group.z = YukariBase.z + Group.y / YukariBase.y;\n"
            "    Group.y = YukariBase.w + Group.y % YukariBase.y;\n";
        Source += Yukari::InvocationIds(Pipeline);
        Source += Pipeline.NativeGroups ? "    comp_main(Worker == 0u);\n}\n" :
            "    comp_main();\n}\n";
        if (Pipeline.Storage && !Pipeline.NativeGroups &&
            !Yukari::LowerWrites(Pipeline, Source))
        {
            return false;
        }
        Yukari::AddGrid(Source, "    uint4 YukariBase;");
        return true;
    }

    struct Storage
    {
        ComPtr<ID3D11Buffer> Resource;
        ComPtr<ID3D11UnorderedAccessView> View;
        ComPtr<ID3D11Buffer> Staging;
        ComPtr<ID3D11ShaderResourceView> Read;

        HRESULT Sample(
            _In_ ID3D11Device* Device,
            _In_ UINT Bytes)
        {
            if (this->Read)
            {
                return S_OK;
            }
            D3D11_SHADER_RESOURCE_VIEW_DESC Info = {};
            Info.Format = DXGI_FORMAT_R32_UINT;
            Info.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            Info.Buffer.NumElements = Bytes / 4;
            return Device->CreateShaderResourceView(this->Resource.Get(),
                &Info, &this->Read);
        }

        VkResult Create(
            _In_ ID3D11Device* Device,
            Yukari::StorageSpan const& Output,
            Yukari::ComputeTarget* Cache = nullptr,
            bool Overwrite = false)
        {
            if (Cache && Cache->Resource)
            {
                this->Resource = static_cast<ID3D11Buffer*>(
                    Cache->Resource.Get());
                this->View = static_cast<ID3D11UnorderedAccessView*>(
                    Cache->Write.Get());
                this->Staging = static_cast<ID3D11Buffer*>(
                    Cache->Staging.Get());
                this->Read = static_cast<ID3D11ShaderResourceView*>(
                    Cache->Read.Get());
                if (!Overwrite && !Output.Resident && Output.Data)
                {
                    ComPtr<ID3D11DeviceContext> Context;
                    Device->GetImmediateContext(&Context);
                    Context->UpdateSubresource(
                        this->Resource.Get(), 0, nullptr, Output.Data, 0, 0);
                }
                return VK_SUCCESS;
            }
            D3D11_BUFFER_DESC Info = {};
            Info.ByteWidth = Output.Bytes;
            Info.BindFlags = D3D11_BIND_UNORDERED_ACCESS |
                D3D11_BIND_SHADER_RESOURCE;
            Info.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
            D3D11_SUBRESOURCE_DATA Initial = {};
            Initial.pSysMem = Overwrite || Output.Resident ?
                nullptr : Output.Data;
            HRESULT Result = Device->CreateBuffer(
                &Info,
                Initial.pSysMem ? &Initial : nullptr,
                &this->Resource);
            if (SUCCEEDED(Result))
            {
                D3D11_UNORDERED_ACCESS_VIEW_DESC Description = {};
                Description.Format = DXGI_FORMAT_R32_TYPELESS;
                Description.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
                Description.Buffer.NumElements = Output.Bytes / 4;
                Description.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
                Result = Device->CreateUnorderedAccessView(
                    this->Resource.Get(), &Description, &this->View);
            }
            if (SUCCEEDED(Result) && Output.Data && !Output.Resident)
            {
                Info.Usage = D3D11_USAGE_STAGING;
                Info.BindFlags = 0;
                Info.MiscFlags = 0;
                Info.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                Result = Device->CreateBuffer(&Info, nullptr, &this->Staging);
            }
            if (FAILED(Result))
            {
                Yukari::Trace("D3D11 storage creation failed: 0x%08lX",
                    Result);
                return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
            if (Cache)
            {
                Cache->Resource = this->Resource;
                Cache->Write = this->View;
                Cache->Staging = this->Staging;
            }
            return VK_SUCCESS;
        }
    };

    VkResult MakeConversion(
        Yukari::ComputeCompiler const& Compiler,
        _In_ ID3D11Device* Device,
        _In_ UINT Lanes,
        _In_ bool Expand,
        ComPtr<IUnknown>& Shader)
    {
        std::string Source = "#define LANES " + std::to_string(Lanes) +
            "u\n#define EXPAND " + (Expand ? "1" : "0") + R"(
Buffer<uint> Input : register(t0);
cbuffer YukariGrid : register(b0) { uint Words; };
RWByteAddressBuffer YukariOutput : register(u0);
[numthreads(128, 1, 1)]
void main(uint3 Id : SV_DispatchThreadID)
{
    uint Word = Id.x + Id.y * 65536u;
    if (Word >= Words) return;
    uint Value = 0;
    [unroll]
    for (uint K = 0; K < LANES; ++K)
    {
        uint Lane = Word * LANES + K;
        uint Shift = K * (32u / LANES);
#if EXPAND
        YukariOutput.Store(Lane * 4u, Input[Word] >> Shift);
#else
        Value |= (Input[Lane] & (LANES == 2u ? 65535u : 255u)) << Shift;
#endif
    }
#if !EXPAND
    YukariOutput.Store(Word * 4u, Value);
#endif
}
)";
        VkPipeline_T Description;
        Description.Storage = true;
        Description.InputCount = 1;
        Description.LocalSizeX = 128;
        Description.LocalSizeY = 1;
        ComPtr<ID3DBlob> Code;
        auto Status = Compiler.Compile(VK_SHADER_STAGE_COMPUTE_BIT,
            Description, Source.data(), Source.size(), Code);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        ComPtr<ID3D11ComputeShader> Object;
        auto Create = [&](ID3D11ComputeShader** Target)
        {
            return Device->CreateComputeShader(Code->GetBufferPointer(),
                Code->GetBufferSize(), nullptr, Target);
        };
        if (FAILED(Compiler.Device->Programs.Acquire(
            Code.Get(), Object, Create)))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        Shader = Object;
        return VK_SUCCESS;
    }

    void Convert(
        _In_ ID3D11DeviceContext* Context,
        _In_ IUnknown* Shader,
        _In_ ID3D11Buffer* Grid,
        Storage& Source,
        Storage& Target,
        _In_ UINT Words)
    {
        Context->CSSetShader(static_cast<ID3D11ComputeShader*>(Shader),
            nullptr, 0);
        Context->CSSetConstantBuffers(0, 1, &Grid);
        Context->CSSetShaderResources(0, 1, Source.Read.GetAddressOf());
        Context->CSSetUnorderedAccessViews(0, 1, Target.View.GetAddressOf(),
            nullptr);
        Context->Dispatch(Words >= 65536 ? 512 : (Words + 127) / 128,
            (Words + 65535) / 65536, 1);
        ID3D11ShaderResourceView* NoInput = nullptr;
        ID3D11UnorderedAccessView* NoOutput = nullptr;
        ID3D11Buffer* NoGrid = nullptr;
        Context->CSSetShaderResources(0, 1, &NoInput);
        Context->CSSetUnorderedAccessViews(0, 1, &NoOutput, nullptr);
        Context->CSSetConstantBuffers(0, 1, &NoGrid);
        Context->CSSetShader(nullptr, nullptr, 0);
    }
}

static VkResult FinishQuery(
    Yukari::NativeDevice const& Native,
    _In_ ID3D11Query* Query,
    _Out_ void* Data,
    UINT Size,
    bool Submitted = false);

namespace
{
    struct PointApi
    {
        using Device = ID3D11Device;
        using Context = ID3D11DeviceContext;
        using Query = ID3D11Query;
        using Statistics = D3D11_QUERY_DATA_PIPELINE_STATISTICS;
        using Vertex = ID3D11VertexShader;
        using Geometry = ID3D11GeometryShader;
        using Pixel = ID3D11PixelShader;
        using Buffer = ID3D11Buffer;
        using Texture = ID3D11Texture2D;
        using Target = ID3D11RenderTargetView;
        using View = ID3D11ShaderResourceView;
        using Sampler = ID3D11SamplerState;
        using BufferDesc = D3D11_BUFFER_DESC;
        using TextureDesc = D3D11_TEXTURE2D_DESC;
        using ViewDesc = D3D11_SHADER_RESOURCE_VIEW_DESC;
        using InitialData = D3D11_SUBRESOURCE_DATA;
        using Box = D3D11_BOX;
        using Mapping = D3D11_MAPPED_SUBRESOURCE;
        static constexpr auto BufferView = D3D11_SRV_DIMENSION_BUFFER;
        static constexpr auto Resource = D3D11_BIND_SHADER_RESOURCE;
        static constexpr auto RenderTarget = D3D11_BIND_RENDER_TARGET;
        static constexpr auto Constant = D3D11_BIND_CONSTANT_BUFFER;
        static constexpr auto StreamOutput = D3D11_BIND_STREAM_OUTPUT;
        static constexpr auto Immutable = D3D11_USAGE_IMMUTABLE;
        static constexpr auto Staging = D3D11_USAGE_STAGING;
        static constexpr auto Read = D3D11_CPU_ACCESS_READ;

        static HRESULT CreateVertex(Device* Object, ID3DBlob* Code,
            Vertex** Shader)
        {
            return Object->CreateVertexShader(Code->GetBufferPointer(),
                Code->GetBufferSize(), nullptr, Shader);
        }

        static HRESULT CreateGeometry(Device* Object, ID3DBlob* Code,
            Geometry** Shader)
        {
            return Object->CreateGeometryShader(Code->GetBufferPointer(),
                Code->GetBufferSize(), nullptr, Shader);
        }

        static HRESULT CreatePixel(Device* Object, ID3DBlob* Code,
            Pixel** Shader)
        {
            return Object->CreatePixelShader(Code->GetBufferPointer(),
                Code->GetBufferSize(), nullptr, Shader);
        }

        static HRESULT CreateStream(
            Device* Object,
            ID3DBlob* Code,
            Geometry** Shader)
        {
            D3D11_SO_DECLARATION_ENTRY Entry = {};
            Entry.SemanticName = "TEXCOORD";
            Entry.ComponentCount = 4;
            UINT Stride = 16;
            return Object->CreateGeometryShaderWithStreamOutput(
                Code->GetBufferPointer(),
                Code->GetBufferSize(),
                &Entry,
                1,
                &Stride,
                1,
                0,
                nullptr,
                Shader);
        }

        static void Bind(
            Context* Commands,
            IUnknown* Vs,
            IUnknown* Gs,
            IUnknown* Ps)
        {
            Commands->VSSetShader(static_cast<Vertex*>(Vs), nullptr, 0);
            Commands->GSSetShader(static_cast<Geometry*>(Gs), nullptr, 0);
            Commands->PSSetShader(static_cast<Pixel*>(Ps), nullptr, 0);
        }

        static void Viewport(Context* Commands, UINT Width, UINT Height)
        {
            D3D11_VIEWPORT Region = { 0, 0, static_cast<float>(Width),
                static_cast<float>(Height), 0, 1 };
            Commands->RSSetViewports(1, &Region);
        }

        static HRESULT CreateCounter(
            _In_ Device* Object,
            _Out_ Query** Counter)
        {
            D3D11_QUERY_DESC Info = {};
            Info.Query = D3D11_QUERY_PIPELINE_STATISTICS;
            return Object->CreateQuery(&Info, Counter);
        }

        static void Begin(Context* Commands, Query* Counter)
        {
            Commands->Begin(Counter);
        }

        static void End(
            _In_ Context* Commands,
            _In_ Query* Counter)
        {
            Commands->End(Counter);
        }

        static VkResult ReadCounter(
            Yukari::NativeDevice const& Native,
            _In_ Query* Counter,
            Statistics& Actual)
        {
            return ::FinishQuery(
                Native,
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
                auto Commands = static_cast<Context*>(Native.Commands.Get());
                Commands->End(static_cast<Query*>(Native.Event.Get()));
            }
            return ::FinishQuery(Native, Counter, &Actual, sizeof(Actual));
        }

        static HRESULT Map(Context* Commands, Texture* Source, Mapping* Data)
        {
            return Commands->Map(Source, 0, D3D11_MAP_READ,
                D3D11_MAP_FLAG_DO_NOT_WAIT, Data);
        }

        static void Unmap(Context* Commands, Texture* Source)
        {
            Commands->Unmap(Source, 0);
        }
    };
}

VkResult Yukari::CreateComputeShader(
    ComputeCompiler const& Compiler,
    _In_reads_bytes_(Length) char const* Source,
    _In_ size_t Length,
    VkPipeline_T& Pipeline)
{
    if (Compiler.Device->Native.Compute == ComputeMode::IndependentVertices)
    {
        return Points::Create<PointApi>(Compiler, Source, Length, Pipeline);
    }
    // A checkpoint invocation reads the preceding immutable publication,
    // never another worker's writes in this dispatch. Physical stripes
    // can therefore split a large logical group without splitting a fence.
    Pipeline.CanStripe |= Pipeline.CheckpointWords != 0;
    auto const& Options = Compiler.Device->Native.Options;
    bool NativeZ = Options.ShaderModel() == 50;
    // Keep one full temporary register file available per worker.
    constexpr UINT Width = D3D11_CS_THREAD_LOCAL_TEMP_REGISTER_POOL /
        D3D11_COMMONSHADER_TEMP_REGISTER_COUNT;
    if (Pipeline.SubgroupWorkers <= Width)
    {
        Pipeline.SubgroupThreads = Pipeline.SubgroupWorkers;
    }
    std::string Hlsl(Source, Length);
    if (!::AddGroupBase(Pipeline, Hlsl, NativeZ))
    {
        Trace("Unsupported DirectCompute entry signature");
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    ComPtr<ID3DBlob> Code;
    VkResult Status = Compiler.Compile(VK_SHADER_STAGE_COMPUTE_BIT,
        Pipeline, Hlsl.data(), Hlsl.size(), Code);
    if (Pipeline.SubgroupThreads > 1 &&
        (Status == VK_ERROR_FEATURE_NOT_PRESENT ||
            Status == VK_PIPELINE_COMPILE_REQUIRED))
    {
        Pipeline.SubgroupThreads = 1;
        Hlsl.assign(Source, Length);
        if (!::AddGroupBase(Pipeline, Hlsl, NativeZ))
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        Status = Compiler.Compile(
            VK_SHADER_STAGE_COMPUTE_BIT,
            Pipeline,
            Hlsl.data(),
            Hlsl.size(),
            Code);
    }
    if (Pipeline.CanStripe && (Status == VK_INCOMPLETE ||
        Status == VK_PIPELINE_COMPILE_REQUIRED))
    {
        Pipeline.Workers = 64;
        Hlsl.assign(Source, Length);
        if (!::AddGroupBase(Pipeline, Hlsl, NativeZ))
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        Status = Compiler.Compile(VK_SHADER_STAGE_COMPUTE_BIT,
            Pipeline, Hlsl.data(), Hlsl.size(), Code);
        if (Status == VK_SUCCESS)
        {
            Trace("SM4 striped workers=%u logical=%u", Pipeline.Workers,
                Pipeline.LocalSizeX * Pipeline.LocalSizeY * Pipeline.LocalSizeZ);
        }
    }
    if (Status != VK_SUCCESS)
    {
        return Status;
    }
    ComPtr<ID3D11Device> Device;
    if (FAILED(Compiler.Device->Native.Device.As(&Device)))
    {
        return VK_ERROR_DEVICE_LOST;
    }
    ComPtr<ID3D11ComputeShader> Shader;
    auto Create = [&](ID3D11ComputeShader** Target)
    {
        return Device->CreateComputeShader(Code->GetBufferPointer(),
            Code->GetBufferSize(), nullptr, Target);
    };
    HRESULT Result = Compiler.Device->Programs.Acquire(
        Code.Get(), Shader, Create);
    if (FAILED(Result))
    {
        return Result == E_OUTOFMEMORY ? VK_ERROR_OUT_OF_DEVICE_MEMORY :
            VK_ERROR_INITIALIZATION_FAILED;
    }
    if (Pipeline.Lanes != 1)
    {
        Status = ::MakeConversion(Compiler, Device.Get(), Pipeline.Lanes,
            true, Pipeline.Expand);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        Status = ::MakeConversion(Compiler, Device.Get(), Pipeline.Lanes,
            false, Pipeline.Pack);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
    }
    Pipeline.Shader = Shader;
    Trace("Compute profile=%s verified local=%u,%u,%u storage=%u "
        "phases=%u", Options.Profile(VK_SHADER_STAGE_COMPUTE_BIT),
        Pipeline.LocalSizeX, Pipeline.LocalSizeY, Pipeline.LocalSizeZ,
        Pipeline.Storage ? 1u : 0u, Pipeline.GroupPhases ? 1u : 0u);
    return VK_SUCCESS;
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
    if (Native.Compute == ComputeMode::IndependentVertices)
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
    auto Context = static_cast<ID3D11DeviceContext*>(Native.Commands.Get());
    ComPtr<ID3D11Device> Device;
    Context->GetDevice(&Device);
    auto Output = Window.Payload;
    // Raw UAVs contain whole words. Pad only the private upload, leave
    // YukariWritable unchanged and copy back just the descriptor bytes.
    std::unique_ptr<uint8_t[]> Padded;
    if (Output.Bytes & 2)
    {
        Padded.reset(new (std::nothrow) uint8_t[Output.Bytes + 2]());
        if (!Padded)
        {
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        ::memcpy(Padded.get(), Output.Data, Output.Bytes);
        Output.Data = Padded.get();
        Output.Bytes += 2;
    }
    ComputeInput<PointApi> Inputs[StorageSlots];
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
    GridConstants Parameters = {};
    Parameters.Info = Bindings.Info;
    if (!Pipeline.ImageOutput && !Pipeline.NativeGroups)
    {
        Parameters.Info.Extent[0] = Window.FirstElement;
        Parameters.Info.Extent[1] = Window.Payload.Bytes / (4 / Pipeline.Lanes);
    }
    Checkpoints Saves;
    auto Prepare = Saves.Prepare(Pipeline, Bindings, Output, Parameters.Info);
    if (Prepare != VK_SUCCESS)
    {
        return Prepare;
    }
    constexpr UINT Slots = D3D11_PS_CS_UAV_REGISTER_COUNT;
    UINT Views = Pipeline.NativeGroups ? Pipeline.AliasCount + 1 : 1;
    Storage Targets[Slots];
    auto& Target = Targets[0];
    Storage Snapshot;
    Storage Expanded;
    auto& Workspace = Native.Workspace;
    ComputeTarget* Cache = nullptr;
    if (Pipeline.Storage && Views == 1 && !Window.Multiple &&
        !Pipeline.CheckpointWords)
    {
        Cache = Workspace.Select(
            Output.Bytes, Pipeline.Lanes, Output.Resident, false);
    }
    if (Pipeline.Storage)
    {
        for (UINT N = 0; N < Views; ++N)
        {
            auto& View = N ? Bindings.Additional[N - 1] : Output;
            auto Status = Targets[N].Create(
                Device.Get(), View, Cache, Window.Overwrite);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
        }
    }
    if (Output.Resident && Pipeline.Lanes == 1 && !Window.Overwrite)
    {
        auto Memory = FromHandle<VkBuffer_T>(Output.Buffer)->Memory;
        auto Offset = static_cast<uint32_t>(Output.Data - Memory->Host);
        NativeBuffer Destination;
        Destination.Resource = Target.Resource;
        Copy(Native, Memory->Parts[Offset / PartBytes], Offset % PartBytes,
            Destination, 0, Output.Bytes);
    }
    ComPtr<ID3D11Buffer> Push;
    if (Bindings.Push)
    {
        if (FAILED(Points::Constants<PointApi>(Device.Get(),
            Workspace.Push, PushBytes, Push)))
        {
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        Workspace.Push.Update<PushBytes>(Context, Push.Get(), Bindings.Push);
    }
    ComPtr<ID3D11Buffer> Grid;
    if (FAILED(Points::Constants<PointApi>(Device.Get(),
        Workspace.Grid, sizeof(Parameters), Grid)))
    {
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    ComPtr<ID3D11Buffer> Extent;
    if (Pipeline.Lanes > 1)
    {
        // Both passes use the same count. Keep it separate from b0 of
        // the application dispatch so none of the three needs restoring.
        UINT Dimensions[4] = {};
        Dimensions[0] = Output.Bytes / 4;
        if (FAILED(Points::Constants<PointApi>(
            Device.Get(),
            Workspace.Extent,
            sizeof(Dimensions),
            Extent)))
        {
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        Workspace.Extent.Update<sizeof(Dimensions)>(
            Context,
            Extent.Get(),
            Dimensions);
        StorageSpan Span;
        Span.Bytes = Output.Bytes * Pipeline.Lanes;
        auto& Saved = Workspace.Expanded;
        // Both kernels are bounded by the current word count. Every
        // expanded lane is overwritten before use, even after shrinking.
        if (!Saved.Resource || Saved.Bytes < Span.Bytes)
        {
            Saved = {};
            Saved.Bytes = Span.Bytes;
        }
        if (Expanded.Create(Device.Get(), Span, &Saved) != VK_SUCCESS ||
            FAILED(Expanded.Sample(Device.Get(), Saved.Bytes)))
        {
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        Saved.Read = Expanded.Read;
        if (Output.Resident)
        {
            // Expand directly from the original typed view. The packed UAV
            // is a distinct destination; no initial copy is necessary.
            auto Result = CreateInputPage<PointApi>(
                Device.Get(), Context, Output, false, Target.Read);
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
        }
        else if (FAILED(Target.Sample(Device.Get(), Output.Bytes)))
        {
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        else if (Cache)
        {
            Cache->Read = Target.Read;
        }
        ::Convert(Context, Pipeline.Expand.Get(), Extent.Get(),
            Target, Expanded, Output.Bytes / 4);
    }
    if (Pipeline.InputCount)
    {
        ID3D11ShaderResourceView* Sources[StorageSlots] = {};
        for (UINT N = 0; N < Pipeline.InputCount; ++N)
        {
            Sources[N] = Inputs[N].Views[0].Get();
            for (UINT Page = 1; Page < Inputs[N].Count; ++Page)
            {
                Context->CSSetShaderResources(
                    PageSlot(N, Page),
                    1,
                    Inputs[N].Views[Page].GetAddressOf());
            }
        }
        Context->CSSetShaderResources(0, Pipeline.InputCount, Sources);
    }
    for (UINT N = 0; N < Pipeline.SampleCount; ++N)
    {
        auto View = static_cast<ID3D11ShaderResourceView*>(
            Bindings.Textures[N].Get());
        Context->CSSetShaderResources(FirstTexture + N, 1, &View);
    }
    if (Bindings.PointStates)
    {
        auto View = static_cast<ID3D11ShaderResourceView*>(
            Bindings.PointStates.Get());
        Context->CSSetShaderResources(PointSlot, 1, &View);
    }
    for (UINT N = 0; N < Pipeline.SamplerCount; ++N)
    {
        auto State = static_cast<ID3D11SamplerState*>(
            Bindings.Samplers[N].Get());
        Context->CSSetSamplers(N, 1, &State);
    }
    ID3D11Buffer* Constants[PushSlot + 1] = {};
    Constants[0] = Grid.Get();
    for (UINT N = 0; N < Pipeline.UniformCount; ++N)
    {
        Constants[FirstUniform + N] = static_cast<ID3D11Buffer*>(
            Bindings.Uniforms[N].Get());
    }
    Constants[PushSlot] = Push.Get();
    UINT SlotsUsed = Push ? PushSlot + 1 : FirstUniform + Pipeline.UniformCount;
    Context->CSSetConstantBuffers(0, SlotsUsed, Constants);
    if (Pipeline.CheckpointWords)
    {
        StorageSpan Span;
        Span.Bytes = Output.Bytes;
        if (Snapshot.Create(Device.Get(), Span) != VK_SUCCESS ||
            FAILED(Snapshot.Sample(Device.Get(), Span.Bytes)))
        {
            Context->ClearState();
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        Context->CopyResource(Snapshot.Resource.Get(), Target.Resource.Get());
        Context->CSSetShaderResources(CheckpointSlot, 1,
            Snapshot.Read.GetAddressOf());
    }
    if (Pipeline.Storage)
    {
        ID3D11UnorderedAccessView* Uavs[Slots] = {};
        for (UINT N = 0; N < Views; ++N)
        {
            auto& View = N ? Bindings.Additional[N - 1] : Output;
            // A range shorter than a word has no accessible raw elements.
            if (!Pipeline.NativeGroups || !View.Discard)
            {
                Uavs[N] = Pipeline.Lanes > 1 ? Expanded.View.Get() :
                    Targets[N].View.Get();
            }
        }
        Context->CSSetUnorderedAccessViews(0, Views, Uavs, nullptr);
        if (Pipeline.NativeGroups)
        {
            Trace("D3D11 native UAVs=%u", Views);
        }
    }
    Context->CSSetShader(static_cast<ID3D11ComputeShader*>(
        Pipeline.Shader.Get()), nullptr, 0);
    // Only CS4 needs to stack complete logical Z planes along Y.
    bool NativeZ = Native.Options.ShaderModel() == 50;
    UINT Threads = Pipeline.LocalSizeX * Pipeline.LocalSizeY *
        Pipeline.LocalSizeZ;
    UINT Stripes = ::GroupStripes(Pipeline);
    UINT Width = DispatchWidth / Stripes;
    UINT Physical = Pipeline.Workers ? Pipeline.Workers * Stripes : Threads;
    UINT Batch = BatchInvocations / Physical / X / Y;
    if (!Batch)
    {
        Batch = 1;
    }
    if (!NativeZ && Batch > MaxGroupCountY / Y)
    {
        Batch = MaxGroupCountY / Y;
    }
    UINT Pass = 0;
    for (UINT Plane = 0; Plane < Z;)
    {
        UINT Planes = Z - Plane < Batch ? Z - Plane : Batch;
        for (uint32_t First = 0; First < X;)
        {
            UINT Count = X - First;
            if (Count > Width)
            {
                Count = Width;
            }
            Parameters.Base[0] = First + Window.FirstGroup + Bindings.Base.X;
            Parameters.Base[1] = Y;
            Parameters.Base[2] = Plane + Bindings.Base.Z;
            Parameters.Base[3] = Bindings.Base.Y;
            Workspace.Grid.Update<sizeof(Parameters)>(
                Context,
                Grid.Get(),
                &Parameters);
            UINT Rows = NativeZ ? Y : Y * Planes;
            UINT Depth = NativeZ ? Planes : 1;
            Context->Dispatch(Count * Stripes, Rows, Depth);
            Trace("Dispatch groups=%u,%u,%u first=%u logical=%u plane=%u/%u "
                "planes=%u stripes=%u", Count * Stripes, Rows, Depth, First,
                X, Plane, Z, Planes, Stripes);
            First += Count;
        }
        Plane += Planes;
        if (Plane != Z || !Pipeline.CheckpointWords)
        {
            continue;
        }
        ID3D11UnorderedAccessView* NoTarget = nullptr;
        ID3D11ShaderResourceView* NoSource = nullptr;
        Context->CSSetUnorderedAccessViews(0, 1, &NoTarget, nullptr);
        Context->CSSetShaderResources(CheckpointSlot, 1, &NoSource);
        if (++Pass % Checkpoints::Interval == 0)
        {
            Context->CopyResource(Target.Staging.Get(), Target.Resource.Get());
            D3D11_MAPPED_SUBRESOURCE Data = {};
            if (Complete(Native) != VK_SUCCESS || FAILED(Context->Map(
                Target.Staging.Get(), 0, D3D11_MAP_READ,
                D3D11_MAP_FLAG_DO_NOT_WAIT, &Data)))
            {
                Context->ClearState();
                return VK_ERROR_DEVICE_LOST;
            }
            auto Result = Saves.Poll(Data.pData, Output.Bytes / 4,
                Output.Bytes, Pass);
            Context->Unmap(Target.Staging.Get(), 0);
            if (Result != VK_NOT_READY)
            {
                if (Result != VK_SUCCESS)
                {
                    Context->ClearState();
                    return Result;
                }
                break;
            }
        }
        Context->CopyResource(Snapshot.Resource.Get(), Target.Resource.Get());
        Context->CSSetShaderResources(CheckpointSlot, 1,
            Snapshot.Read.GetAddressOf());
        Context->CSSetUnorderedAccessViews(0, 1, Target.View.GetAddressOf(),
            nullptr);
        Plane = 0;
    }
    Context->ClearState();
    if (!Pipeline.Storage)
    {
        return VK_SUCCESS;
    }
    if (Pipeline.Lanes > 1)
    {
        ::Convert(Context, Pipeline.Pack.Get(), Extent.Get(),
            Expanded, Target, Output.Bytes / 4);
        Trace("D3D11 packed GPU conversion lanes=%u", Pipeline.Lanes);
    }
    if (Window.Result)
    {
        Window.Result->Resource = Target.Resource;
        return VK_SUCCESS;
    }
    for (UINT N = 0; N < Views; ++N)
    {
        Context->CopyResource(Targets[N].Staging.Get(),
            Targets[N].Resource.Get());
    }
    if (Complete(Native) != VK_SUCCESS)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    // Do not publish a prefix if mapping a later native output fails.
    D3D11_MAPPED_SUBRESOURCE Maps[Slots] = {};
    for (UINT N = 0; N < Views; ++N)
    {
        if (FAILED(Context->Map(
            Targets[N].Staging.Get(),
            0,
            D3D11_MAP_READ,
            D3D11_MAP_FLAG_DO_NOT_WAIT,
            &Maps[N])))
        {
            while (N)
            {
                Context->Unmap(Targets[--N].Staging.Get(), 0);
            }
            return VK_ERROR_DEVICE_LOST;
        }
    }
    for (UINT N = 0; N < Views; ++N)
    {
        auto const& View = N ? Bindings.Additional[N - 1] : Window.Payload;
        ::memcpy(View.Data, Maps[N].pData, View.Bytes);
        Context->Unmap(Targets[N].Staging.Get(), 0);
        if (N)
        {
            Trace("D3D11 additional UAV u%u readback bytes=%u", N, View.Bytes);
        }
        else
        {
            Trace("D3D11 raw readback bytes=%u", View.Bytes);
        }
    }
    return VK_SUCCESS;
}

static VkResult FinishQuery(
    Yukari::NativeDevice const& Native,
    _In_ ID3D11Query* Query,
    _Out_ void* Data,
    UINT Size,
    bool Submitted)
{
    auto Context = static_cast<ID3D11DeviceContext*>(Native.Commands.Get());
    if (!Submitted)
    {
        Context->End(Query);
        Context->Flush();
    }
    Yukari::CompletionWait Wait;
    do
    {
        HRESULT Result = Context->GetData(Query, Data, Size,
            D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (Result == S_OK)
        {
            return VK_SUCCESS;
        }
        if (FAILED(Result))
        {
            break;
        }
    } while (Wait.Continue(Native.Device.Get()));
    return VK_ERROR_DEVICE_LOST;
}

VkResult Yukari::CollectSamples(NativeDevice const& Native, uint64_t& Total)
{
    auto Query = static_cast<ID3D11Query*>(Native.Occlusion.Get());
    uint64_t Samples = 0;
    auto Result = ::FinishQuery(Native, Query, &Samples, sizeof(Samples));
    if (Result == VK_SUCCESS)
    {
        Total += Samples;
        Trace("D3D11 occlusion samples=%llu", Samples);
    }
    return Result;
}

VkResult Yukari::ReadTimestamp(NativeDevice const& Native, uint64_t& Ticks)
{
    ComPtr<ID3D11Device> Device;
    ComPtr<ID3D11Query> Query;
    D3D11_QUERY_DESC Info = { D3D11_QUERY_TIMESTAMP, 0 };
    if (FAILED(Native.Device.As(&Device)) ||
        FAILED(Device->CreateQuery(&Info, Query.GetAddressOf())))
    {
        return VK_ERROR_DEVICE_LOST;
    }
    return ::FinishQuery(Native, Query.Get(), &Ticks, sizeof(Ticks));
}

VkResult Yukari::Complete(
    NativeDevice const& Native,
    bool Submitted)
{
    auto Event = static_cast<ID3D11Query*>(Native.Event.Get());
    BOOL Finished = FALSE;
    if (::FinishQuery(Native, Event, &Finished, sizeof(Finished), Submitted) !=
        VK_SUCCESS || !Finished ||
        Points::Retire<PointApi>(Native) != VK_SUCCESS)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    Trace("D3D11_QUERY_EVENT complete");
    return VK_SUCCESS;
}
