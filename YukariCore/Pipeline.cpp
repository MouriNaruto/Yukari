/*
 * PROJECT:    Yukari
 * FILE:       Pipeline.cpp
 * PURPOSE:    Graphics pipelines and device-local DXBC cache
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include <cstring>
#include <string>
#include <wrl/implements.h>

DXGI_FORMAT Yukari::VertexFormat(VkFormat Format)
{
    if (TexelBytes(Format) && Format != VK_FORMAT_B10G11R11_UFLOAT_PACK32 &&
        Format != VK_FORMAT_A2B10G10R10_UINT_PACK32)
    {
        return TexelFormat(Format);
    }
    switch (Format)
    {
    case VK_FORMAT_R16_UNORM:
        return DXGI_FORMAT_R16_UNORM;
    case VK_FORMAT_R16_SNORM:
        return DXGI_FORMAT_R16_SNORM;
    case VK_FORMAT_R16G16_UNORM:
        return DXGI_FORMAT_R16G16_UNORM;
    case VK_FORMAT_R16G16_SNORM:
        return DXGI_FORMAT_R16G16_SNORM;
    case VK_FORMAT_R16G16B16A16_UNORM:
        return DXGI_FORMAT_R16G16B16A16_UNORM;
    case VK_FORMAT_R16G16B16A16_SNORM:
        return DXGI_FORMAT_R16G16B16A16_SNORM;
    case VK_FORMAT_R32G32B32_UINT:
        return DXGI_FORMAT_R32G32B32_UINT;
    case VK_FORMAT_R32G32B32_SINT:
        return DXGI_FORMAT_R32G32B32_SINT;
    case VK_FORMAT_R32G32B32_SFLOAT:
        return DXGI_FORMAT_R32G32B32_FLOAT;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

uint32_t Yukari::VertexBytes(VkFormat Format)
{
    switch (Format)
    {
    case VK_FORMAT_R16_UNORM:
    case VK_FORMAT_R16_SNORM:
        return 2;
    case VK_FORMAT_R16G16_UNORM:
    case VK_FORMAT_R16G16_SNORM:
        return 4;
    case VK_FORMAT_R16G16B16A16_UNORM:
    case VK_FORMAT_R16G16B16A16_SNORM:
        return 8;
    default:
        auto Bytes = TexelBytes(Format);
        return Bytes ? Bytes : 3 * sizeof(uint32_t);
    }
}

VkResult Yukari::IndexInput::Prepare(Draw const& Command)
{
    auto const& State = Command.State;
    this->Format = State.IndexBytes == 2 ? DXGI_FORMAT_R16_UINT :
        DXGI_FORMAT_R32_UINT;
    this->Offset = State.IndexOffset;
    this->First = Command.First;
    this->Widen = nullptr;
    bool Restart = State.Pipeline->PrimitiveRestart;
    if (State.Pipeline->Strip)
    {
        Trace("Indexed strip count=%u indexBytes=%u restart=%u",
            Command.Count, State.IndexBytes, Restart ? 1u : 0u);
    }
    if (Restart || State.IndexBytes == 4)
    {
        return VK_SUCCESS;
    }

    // FL10_0 reserves the all-ones value even for point-list fetches.
    // Without restart 0xffff is a real vertex. Fetch R16_UINT and stream out
    // R32_UINT on the GPU, before applying the signed base vertex.
    constexpr char Source[] =
        "uint main(uint i : TEXCOORD0) : TEXCOORD0 { return i; }";
    auto& Code = State.Indices->Device->IndexVertex;
    if (!Code)
    {
        VkResult Result = CompileGraphicsShader(State.Indices->Device->Native,
            VK_SHADER_STAGE_VERTEX_BIT, Source, sizeof(Source) - 1, Code);
        if (Result != VK_SUCCESS)
        {
            Code.Reset();
            return Result;
        }
    }
    this->Widen = Code.Get();
    this->Format = DXGI_FORMAT_R32_UINT;
    this->First = 0;
    this->Offset = 0;
    return VK_SUCCESS;
}

namespace
{
    // A cache lock cannot protect a compiler blob's Release in another
    // thread after pipeline creation. Only the WRL owner is shared. Keep
    // the compiler's reference private for the lifetime of the DXBC.
    class SharedBytecode final : public Microsoft::WRL::RuntimeClass<
        Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
        ID3DBlob>
    {
    private:
        Yukari::ComPtr<ID3DBlob> m_Storage;
        void* m_Data;
        SIZE_T m_Size;

    public:
        explicit SharedBytecode(ID3DBlob* Storage) noexcept :
            m_Storage(Storage),
            m_Data(Storage->GetBufferPointer()),
            m_Size(Storage->GetBufferSize())
        {
        }

        LPVOID STDMETHODCALLTYPE GetBufferPointer() override
        {
            return this->m_Data;
        }

        SIZE_T STDMETHODCALLTYPE GetBufferSize() override
        {
            return this->m_Size;
        }
    };
}

struct Yukari::CachedShader
{
    VkShaderStageFlagBits Stage;
    std::string Source;
    ComPtr<ID3DBlob> Code;
    uint64_t Ticket = 0;

    bool Share(ComPtr<ID3DBlob>& Compiled)
    {
        this->Code = Microsoft::WRL::Make<SharedBytecode>(Compiled.Get());
        if (!this->Code)
        {
            return false;
        }
        Compiled = this->Code;
        return true;
    }

    size_t Bytes() const
    {
        return this->Source.size() + this->Code->GetBufferSize();
    }

    bool Matches(
        VkShaderStageFlagBits Kind,
        char const* Text,
        size_t Length) const
    {
        return this->Stage == Kind && this->Source.size() == Length &&
            !::memcmp(this->Source.data(), Text, Length);
    }
};

// Keep small, frequently recreated shaders from evicting an entire set
// of expensive stages. Preserve the existing source + DXBC byte budget and
// the separate per-VkPipelineCache limit. A live cache may retain an evicted
// entry, but the device will no longer import its ticket.
static void Remember(
    VkDevice Device,
    std::shared_ptr<Yukari::CachedShader> const& Entry)
{
    std::lock_guard<std::mutex> Lock(Device->CacheMutex);
    auto Ticket = ++Device->NextTicket;
    while (Ticket - Device->FirstTicket >= Yukari::RecentEntries ||
        Device->CachedBytes + Entry->Bytes() > Yukari::RecentBytes)
    {
        auto& Old = Device->Recent[Device->FirstTicket % Yukari::RecentEntries];
        Device->CachedBytes -= Old->Bytes();
        Old.reset();
        ++Device->FirstTicket;
    }
    Entry->Ticket = Ticket;
    Device->Recent[Ticket % Yukari::RecentEntries] = Entry;
    Device->CachedBytes += Entry->Bytes();
}

struct VkPipelineCache_T
{
    uint64_t Identity = Yukari::NewCacheIdentity();
    VkDevice Device = nullptr;
    VkPipelineCacheHeaderVersionOne Header = {};
    std::mutex Mutex;
    std::shared_ptr<Yukari::CachedShader> Entries[Yukari::CacheEntries];
    uint32_t Count = 0;
    uint32_t Next = 0;

    void Insert(std::shared_ptr<Yukari::CachedShader> const& Entry)
    {
        for (uint32_t N = 0; N < this->Count; ++N)
        {
            auto const& Existing = this->Entries[N];
            if (Entry->Stage == Existing->Stage &&
                Entry->Source == Existing->Source)
            {
                return;
            }
        }
        this->Entries[this->Next] = Entry;
        this->Next = (this->Next + 1) % Yukari::CacheEntries;
        if (this->Count < Yukari::CacheEntries)
        {
            ++this->Count;
        }
    }
};

uint64_t Yukari::CacheIdentity(VkPipelineCache Cache)
{
    return Cache ? FromHandle<VkPipelineCache_T>(Cache)->Identity : 0;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineCache(
    VkDevice device,
    VkPipelineCacheCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkPipelineCache* pPipelineCache)
{
    *pPipelineCache = VK_NULL_HANDLE;
    constexpr auto External = VK_PIPELINE_CACHE_CREATE_EXTERNALLY_SYNCHRONIZED_BIT;
    if (pCreateInfo->flags && (!device->CacheControl ||
        pCreateInfo->flags != External))
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    auto Cache = Yukari::Allocate<VkPipelineCache_T>(pAllocator,
        VK_SYSTEM_ALLOCATION_SCOPE_CACHE);
    if (!Cache)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Cache->Device = device;
    auto& Header = Cache->Header;
    VkPhysicalDeviceProperties Properties = {};
    ::vkGetPhysicalDeviceProperties(device->PhysicalDevice, &Properties);
    Header.headerSize = sizeof(Header);
    Header.headerVersion = VK_PIPELINE_CACHE_HEADER_VERSION_ONE;
    Header.vendorID = Properties.vendorID;
    Header.deviceID = Properties.deviceID;
    ::memcpy(Header.pipelineCacheUUID, Properties.pipelineCacheUUID,
        VK_UUID_SIZE);

    // The payload contains device-local lookup hints, never executable
    // bytes. Expired hints miss; even a stale or forged ticket cannot
    // bypass the full source and stage comparison at pipeline creation.
    auto Data = static_cast<uint8_t const*>(pCreateInfo->pInitialData);
    auto Bytes = pCreateInfo->initialDataSize;
    if (Data && Bytes >= sizeof(Header) &&
        Bytes <= sizeof(Header) + Yukari::CacheEntries * sizeof(uint64_t) &&
        !::memcmp(Data, &Header, sizeof(Header)))
    {
        std::lock_guard<std::mutex> Lock(device->CacheMutex);
        for (size_t N = sizeof(Header); N + sizeof(uint64_t) <= Bytes;
            N += sizeof(uint64_t))
        {
            uint64_t Ticket;
            ::memcpy(&Ticket, Data + N, sizeof(Ticket));
            auto& Entry = device->Recent[Ticket % Yukari::RecentEntries];
            if (Entry && Entry->Ticket == Ticket)
            {
                Cache->Insert(Entry);
            }
        }
        Yukari::Trace("Graphics cache imported=%u", Cache->Count);
    }
    *pPipelineCache = Yukari::ToHandle<VkPipelineCache>(Cache);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyPipelineCache(
    VkDevice device,
    VkPipelineCache pipelineCache,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(
        Yukari::FromHandle<VkPipelineCache_T>(pipelineCache), pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPipelineCacheData(
    VkDevice device,
    VkPipelineCache pipelineCache,
    size_t* pDataSize,
    void* pData)
{
    UNREFERENCED_PARAMETER(device);
    auto Cache = Yukari::FromHandle<VkPipelineCache_T>(pipelineCache);
    std::lock_guard<std::mutex> Lock(Cache->Mutex);
    auto const& Header = Cache->Header;
    size_t Bytes = sizeof(Header) + Cache->Count * sizeof(uint64_t);
    if (!pData)
    {
        *pDataSize = Bytes;
        return VK_SUCCESS;
    }
    auto Data = static_cast<uint8_t*>(pData);
    size_t Written = 0;
    if (*pDataSize >= sizeof(Header))
    {
        ::memcpy(Data, &Header, sizeof(Header));
        Written = sizeof(Header);
        for (uint32_t N = 0; N < Cache->Count &&
            *pDataSize - Written >= sizeof(uint64_t); ++N)
        {
            auto Ticket = Cache->Entries[N]->Ticket;
            ::memcpy(Data + Written, &Ticket, sizeof(Ticket));
            Written += sizeof(Ticket);
        }
    }
    *pDataSize = Written;
    return Written == Bytes ? VK_SUCCESS : VK_INCOMPLETE;
}

VKAPI_ATTR VkResult VKAPI_CALL vkMergePipelineCaches(
    VkDevice device,
    VkPipelineCache dstCache,
    uint32_t srcCacheCount,
    VkPipelineCache const* pSrcCaches)
{
    UNREFERENCED_PARAMETER(device);
    auto Target = Yukari::FromHandle<VkPipelineCache_T>(dstCache);
    for (uint32_t Index = 0; Index < srcCacheCount; ++Index)
    {
        auto Source = Yukari::FromHandle<VkPipelineCache_T>(pSrcCaches[Index]);
        std::scoped_lock Lock(Target->Mutex, Source->Mutex);
        for (uint32_t N = 0; N < Source->Count; ++N)
        {
            Target->Insert(Source->Entries[N]);
        }
    }
    return VK_SUCCESS;
}

// Cache only complete native sources, after specialization, resource and
// workgroup lowering and insertion of the backend-specific entry point.
// Each device fixes the compute entry (YukariInvoke or main) and shader
// model at creation. Geometry and pixel use their own keys.
VkResult Yukari::ComputeCompiler::Compile(
    VkShaderStageFlagBits Stage,
    VkPipeline_T const& Pipeline,
    char const* Source,
    size_t Length,
    ComPtr<ID3DBlob>& Code) const
{
    auto Object = FromHandle<VkPipelineCache_T>(this->Cache);
    std::shared_ptr<CachedShader> Match;
    auto Find = [&](auto const& Entries)
    {
        for (auto const& Entry : Entries)
        {
            if (Entry && Entry->Matches(Stage, Source, Length))
            {
                Match = Entry;
                break;
            }
        }
    };
    if (Object)
    {
        std::lock_guard<std::mutex> Lock(Object->Mutex);
        Find(Object->Entries);
    }
    if (!Match)
    {
        std::lock_guard<std::mutex> Lock(this->Device->CacheMutex);
        Find(this->Device->Recent);
    }
    Code.Reset();
    if (Match)
    {
        Code = Match->Code;
        Trace("Compute DXBC cache hit stage=%u", Stage);
    }
    else if (this->CachedOnly)
    {
        return VK_PIPELINE_COMPILE_REQUIRED;
    }
    // Even hits must pass reflection for the current layout and group size.
    VkResult Result = (Stage == VK_SHADER_STAGE_COMPUTE_BIT ||
        Stage == VK_SHADER_STAGE_GEOMETRY_BIT) ?
        CompileShader(this->Device->Native, Stage, Pipeline,
            Source, Length, Code) :
        CompileGraphicsShader(this->Device->Native, Stage, Source,
            Length, Code);
    if (Result != VK_SUCCESS)
    {
        return Result;
    }
    if (!Match && Length <= 1024 * 1024 &&
        Code->GetBufferSize() <= 1024 * 1024 - Length)
    {
        Match = std::make_shared<CachedShader>();
        Match->Stage = Stage;
        Match->Source.assign(Source, Length);
        if (!Match->Share(Code))
        {
            return VK_SUCCESS;
        }
        ::Remember(this->Device, Match);
    }
    if (Object && Match)
    {
        std::lock_guard<std::mutex> Lock(Object->Mutex);
        Object->Insert(Match);
    }
    return VK_SUCCESS;
}

VkResult Yukari::CompileCached(
    NativeDevice const& Native,
    VkPipelineCache Cache,
    bool CachedOnly,
    VkShaderStageFlagBits Stage,
    char const* Source,
    size_t Length,
    ComPtr<ID3DBlob>& Code)
{
    if (!Cache)
    {
        return CachedOnly ? VK_PIPELINE_COMPILE_REQUIRED :
            CompileGraphicsShader(Native, Stage, Source, Length, Code);
    }
    auto Object = FromHandle<VkPipelineCache_T>(Cache);
    std::lock_guard<std::mutex> Lock(Object->Mutex);
    for (uint32_t N = 0; N < Object->Count; ++N)
    {
        auto const& Entry = Object->Entries[N];
        if (Entry->Matches(Stage, Source, Length))
        {
            Code = Entry->Code;
            Trace("Graphics DXBC cache hit stage=%u", Stage);
            return VK_SUCCESS;
        }
    }
    if (CachedOnly)
    {
        return VK_PIPELINE_COMPILE_REQUIRED;
    }
    VkResult Result = CompileGraphicsShader(Native, Stage, Source, Length,
        Code);
    if (Result == VK_SUCCESS && Length <= 1024 * 1024 &&
        Code->GetBufferSize() <= 1024 * 1024 - Length)
    {
        auto Entry = std::make_shared<CachedShader>();
        Entry->Stage = Stage;
        Entry->Source.assign(Source, Length);
        if (!Entry->Share(Code))
        {
            return VK_SUCCESS;
        }
        ::Remember(Object->Device, Entry);
        Object->Insert(Entry);
    }
    return Result;
}

namespace
{
    VkBlendFactor AlphaFactor(VkBlendFactor Factor)
    {
        switch (Factor)
        {
        case VK_BLEND_FACTOR_SRC_COLOR:
            return VK_BLEND_FACTOR_SRC_ALPHA;
        case VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR:
            return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case VK_BLEND_FACTOR_DST_COLOR:
            return VK_BLEND_FACTOR_DST_ALPHA;
        case VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR:
            return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case VK_BLEND_FACTOR_SRC_ALPHA_SATURATE:
            return VK_BLEND_FACTOR_ONE;
        default:
            return Factor;
        }
    }

    bool SetEquation(VkPipelineColorBlendAttachmentState& Blend,
        bool& Color, bool& Alpha)
    {
        if (!Blend.blendEnable)
        {
            return true;
        }
        if (Blend.colorBlendOp > VK_BLEND_OP_MAX ||
            Blend.alphaBlendOp > VK_BLEND_OP_MAX ||
            Blend.srcColorBlendFactor > VK_BLEND_FACTOR_SRC_ALPHA_SATURATE ||
            Blend.dstColorBlendFactor > VK_BLEND_FACTOR_SRC_ALPHA_SATURATE ||
            Blend.srcAlphaBlendFactor > VK_BLEND_FACTOR_SRC_ALPHA_SATURATE ||
            Blend.dstAlphaBlendFactor > VK_BLEND_FACTOR_SRC_ALPHA_SATURATE)
        {
            return false;
        }
        Blend.srcAlphaBlendFactor = ::AlphaFactor(Blend.srcAlphaBlendFactor);
        Blend.dstAlphaBlendFactor = ::AlphaFactor(Blend.dstAlphaBlendFactor);
        if (Blend.colorBlendOp == VK_BLEND_OP_MIN ||
            Blend.colorBlendOp == VK_BLEND_OP_MAX)
        {
            Blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            Blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        }
        // D3D provides one RGBA blend factor. A simultaneous request for
        // constant RGB and replicated alpha needs a second pixel output.
        for (auto Factor : { Blend.srcColorBlendFactor,
            Blend.dstColorBlendFactor })
        {
            Color |= Factor == VK_BLEND_FACTOR_CONSTANT_COLOR ||
                Factor == VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
            Alpha |= Factor == VK_BLEND_FACTOR_CONSTANT_ALPHA ||
                Factor == VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
        }
        return true;
    }

    bool SetBlend(VkPipeline_T& Pipeline,
        VkPipelineColorBlendStateCreateInfo const& Info, bool Independent)
    {
        bool Color = false;
        bool Alpha = false;
        Pipeline.BlendTargets = Independent ? Info.attachmentCount :
            std::min(Info.attachmentCount, 1u);
        for (uint32_t N = 0; N < Pipeline.BlendTargets; ++N)
        {
            auto& Blend = Pipeline.Blends[N];
            Blend = Info.pAttachments[N];
            if (!::SetEquation(Blend, Color, Alpha))
            {
                return false;
            }
            Pipeline.Blending |= Blend.blendEnable != VK_FALSE;
        }
        Pipeline.ReplicateAlpha = Alpha && !Color;
        Pipeline.SeparateAlpha = Alpha && Color;
        return !Pipeline.SeparateAlpha || Info.attachmentCount == 1;
    }

    VkResult CreateVertexWriter(
        VkDevice Device,
        VkPipelineCache Cache,
        VkPipelineVertexInputStateCreateInfo const* Inputs,
        ID3DBlob* Vertex,
        VkPipeline_T& Pipeline)
    {
        constexpr char Point[] =
            "uint main(nointerpolation uint Word : TEXCOORD0) : SV_Target0 "
            "{ return Word; }";
        Yukari::ComPtr<ID3DBlob> Pixel;
        auto Status = Yukari::CompileCached(Device->Native, Cache,
            Pipeline.CachedOnly, VK_SHADER_STAGE_FRAGMENT_BIT, Point,
            sizeof(Point) - 1, Pixel);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        std::shared_ptr<VkPipeline_T> Writer;
        try
        {
            Writer = std::make_shared<VkPipeline_T>(Pipeline);
        }
        catch (std::bad_alloc const&)
        {
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        static_cast<Yukari::StageMap&>(*Writer) = {};
        Writer->LoadCount = 0;
        Writer->Topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        Writer->RasterSamples = VK_SAMPLE_COUNT_1_BIT;
        Writer->SampleMask = 1;
        Writer->AlphaToCoverage = false;
        Writer->StencilTest = false;
        Writer->Discard = false;
        Writer->Blending = false;
        Writer->SeparateAlpha = false;
        Writer->BlendTargets = 0;
        Writer->DynamicBias = false;
        VkPipelineRasterizationStateCreateInfo Raster = {};
        VkGraphicsPipelineCreateInfo Info = {};
        Info.pRasterizationState = &Raster;
        Info.pVertexInputState = Inputs;
        Status = Yukari::CreateGraphicsState(Device->Native, Info, Vertex,
            Pixel.Get(), *Writer);
        if (Status == VK_SUCCESS)
        {
            Pipeline.VertexWriter = std::move(Writer);
        }
        return Status;
    }

    VkResult CreatePipeline(
        VkDevice Device,
        VkPipelineCache Cache,
        VkGraphicsPipelineCreateInfo const& Info,
        VkPipeline_T& Pipeline)
    {
        auto Layout = Yukari::FromHandle<VkPipelineLayout_T>(Info.layout);
        if (!Layout || Layout->Device != Device || !Info.renderPass ||
            Info.subpass >= Yukari::FromHandle<VkRenderPass_T>(
                Info.renderPass)->PhaseCount || !Info.pVertexInputState ||
            !Info.pInputAssemblyState || !Info.pRasterizationState ||
            ((Info.flags & Yukari::ControlFlags) && !Device->CacheControl))
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        Pipeline.Subpass = Info.subpass;
        auto const& Input = *Info.pVertexInputState;
        auto const& Raster = *Info.pRasterizationState;
        Pipeline.CachedOnly = (Info.flags &
            VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) != 0;
        Pipeline.Discard = Raster.rasterizerDiscardEnable != VK_FALSE;
        auto Pass = Yukari::FromHandle<VkRenderPass_T>(Info.renderPass);
        auto const& Phase = Pass->Phases[Info.subpass];
        Pipeline.ViewMask = Phase.ViewMask;
        // Unused attachment slots preserve locations but require no blend
        // state. Exclude depth, resolve and input references from the mask.
        bool Color = (Phase.Active & ((1u << Yukari::ColorSlots) - 1)) != 0;
        VkPipelineColorBlendStateCreateInfo Empty = {};
        auto Blend = Color ? Info.pColorBlendState : &Empty;
        auto View = Info.pViewportState;
        auto Depth = Info.pDepthStencilState;
        Pipeline.Topology = Info.pInputAssemblyState->topology;
        Pipeline.Strip =
            Pipeline.Topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP ||
            Pipeline.Topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        if (Raster.cullMode == VK_CULL_MODE_FRONT_AND_BACK &&
            Pipeline.Topology >= VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
        {
            // Submit the vertex stage, but no triangles may rasterize.
            Pipeline.Discard = true;
        }
        Pipeline.PrimitiveRestart =
            Info.pInputAssemblyState->primitiveRestartEnable != VK_FALSE;
        auto Slots = Device->Native.Options.VertexInputs();
        if (Input.vertexAttributeDescriptionCount > Slots ||
            Input.vertexBindingDescriptionCount > Slots ||
            Pipeline.Topology > VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN ||
            Raster.depthClampEnable || !Info.stageCount || Info.stageCount > 2)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        auto Samples = Info.pMultisampleState;
        if (!Pipeline.Discard && (!View || !Samples || !Blend ||
            View->viewportCount != 1 || View->scissorCount != 1 ||
            (Samples->rasterizationSamples != VK_SAMPLE_COUNT_1_BIT &&
                Samples->rasterizationSamples != VK_SAMPLE_COUNT_4_BIT) ||
            Samples->alphaToOneEnable ||
            Blend->attachmentCount > Yukari::ColorSlots ||
            Blend->logicOpEnable ||
            !::SetBlend(Pipeline, *Blend, Device->IndependentBlend) ||
            (Depth && Depth->depthBoundsTestEnable)))
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        if (!Pipeline.Discard)
        {
            Pipeline.RasterSamples = Samples->rasterizationSamples;
            Pipeline.AlphaToCoverage =
                Samples->alphaToCoverageEnable != VK_FALSE;
            if (Depth && Depth->stencilTestEnable)
            {
                Pipeline.StencilTest = true;
                Pipeline.Stencil[0] = Depth->front;
                Pipeline.Stencil[1] = Depth->back;
            }
            if (Samples->pSampleMask)
            {
                Pipeline.SampleMask = Samples->pSampleMask[0];
            }
        }
        if (Input.vertexAttributeDescriptionCount)
        {
            for (uint32_t N = 0; N < Input.vertexBindingDescriptionCount; ++N)
            {
                auto const& Binding = Input.pVertexBindingDescriptions[N];
                if (Binding.binding >= Slots ||
                    (Binding.inputRate != VK_VERTEX_INPUT_RATE_VERTEX &&
                        Binding.inputRate != VK_VERTEX_INPUT_RATE_INSTANCE) ||
                    Binding.stride > 2048)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Pipeline.Stride[Binding.binding] = Binding.stride;
                Pipeline.InstanceRate[Binding.binding] =
                    Binding.inputRate == VK_VERTEX_INPUT_RATE_INSTANCE;
            }
            for (uint32_t N = 0; N < Input.vertexAttributeDescriptionCount; ++N)
            {
                auto const& Attribute = Input.pVertexAttributeDescriptions[N];
                auto Format = Yukari::VertexFormat(Attribute.format);
                if (Attribute.binding >= Slots || Attribute.location >= Slots ||
                    Attribute.offset > 2047 || Format == DXGI_FORMAT_UNKNOWN)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                if (Yukari::BgraOrder(Attribute.format))
                {
                    Pipeline.BgraInputs |= 1u << Attribute.location;
                }
                Pipeline.AttributeMask |= 1u << Attribute.location;
                Pipeline.AttributeBinding[Attribute.location] =
                    Attribute.binding;
                Pipeline.AttributeOffset[Attribute.location] = Attribute.offset;
                uint32_t Bytes = Yukari::VertexBytes(Attribute.format);
                auto& End = Pipeline.AttributeEnd[Attribute.binding];
                if (End < Attribute.offset + Bytes)
                {
                    End = Attribute.offset + Bytes;
                }
            }
        }
        bool DynamicBias = false;
        if (Info.pDynamicState)
        {
            auto const& Dynamic = *Info.pDynamicState;
            for (uint32_t Index = 0; Index < Dynamic.dynamicStateCount; ++Index)
            {
                switch (Dynamic.pDynamicStates[Index])
                {
                case VK_DYNAMIC_STATE_VIEWPORT:
                    Pipeline.DynamicViewport = true;
                    break;
                case VK_DYNAMIC_STATE_SCISSOR:
                    Pipeline.DynamicScissor = true;
                    break;
                case VK_DYNAMIC_STATE_DEPTH_BIAS:
                    DynamicBias = true;
                    break;
                case VK_DYNAMIC_STATE_BLEND_CONSTANTS:
                    Pipeline.DynamicBlend = true;
                    break;
                case VK_DYNAMIC_STATE_POLYGON_MODE_EXT:
                    if (!Device->Native.Options.GuardPolygonMode)
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    Pipeline.DynamicPolygonMode = true;
                    break;
                case VK_DYNAMIC_STATE_LINE_WIDTH:
                case VK_DYNAMIC_STATE_DEPTH_BOUNDS:
                    break;
                case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK:
                    Pipeline.DynamicReadMask = true;
                    break;
                case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK:
                    Pipeline.DynamicWriteMask = true;
                    break;
                case VK_DYNAMIC_STATE_STENCIL_REFERENCE:
                    Pipeline.DynamicReference = true;
                    break;
                default:
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
            }
        }
        if (!Pipeline.DynamicPolygonMode &&
            Raster.polygonMode != VK_POLYGON_MODE_FILL)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        if (!Pipeline.Discard && !Pipeline.DynamicBlend &&
            Pipeline.Blending)
        {
            ::memcpy(Pipeline.BlendConstants, Blend->blendConstants,
                sizeof(Pipeline.BlendConstants));
        }
        if (Raster.depthBiasEnable)
        {
            Pipeline.DynamicBias = DynamicBias;
        }
        if (Pipeline.Discard)
        {
            Pipeline.Viewport = { 0, 0, 1, 1, 0, 1 };
            Pipeline.DynamicViewport = false;
            Pipeline.DynamicScissor = false;
        }
        else
        {
            if (!Pipeline.DynamicViewport)
            {
                Pipeline.Viewport = *View->pViewports;
            }
            if (!Pipeline.DynamicScissor)
            {
                Pipeline.Scissor = *View->pScissors;
            }
        }
        Yukari::ComPtr<ID3DBlob> Vertex;
        Yukari::ComPtr<ID3DBlob> Pixel;
        Yukari::GeneratedStages Stages;
        // DXBC links by physical register, not TEXCOORD number. Determine
        // the consumer's locations before emitting the vertex signature.
        uint64_t FragmentInputs = UINT64_MAX;
        bool Reverse = Info.stageCount == 2 &&
            Info.pStages[0].stage == VK_SHADER_STAGE_VERTEX_BIT;
        for (uint32_t Index = 0; Index < Info.stageCount; ++Index)
        {
            auto const& Stage = Info.pStages[Reverse ? 1 - Index : Index];
            if (Stage.stage != VK_SHADER_STAGE_VERTEX_BIT &&
                Stage.stage != VK_SHADER_STAGE_FRAGMENT_BIT)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            bool IsVertex = Stage.stage == VK_SHADER_STAGE_VERTEX_BIT;
            auto& Code = IsVertex ? Vertex : Pixel;
            auto& Map = static_cast<Yukari::StageMap&>(Pipeline);
            if (IsVertex)
            {
                std::swap(Map, Pipeline.VertexMap);
            }
            VkResult Result = Yukari::TranslateGraphics(Device->Native,
                Stage, *Layout, Pipeline, Cache, FragmentInputs, Code, Stages);
            if (IsVertex)
            {
                std::swap(Map, Pipeline.VertexMap);
            }
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
        }
        bool Counter = Pipeline.FragmentCounter != UINT32_MAX;
        if (Counter)
        {
            if (Pipeline.InputCount || Pipeline.VertexWriter ||
                Pipeline.LoadCount || !Color || Pipeline.SampleCount ||
                Pipeline.VertexMap.SampleCount)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
        }
        else if (Pipeline.FragmentWriter)
        {
            bool Image = Pipeline.FragmentWriter->Output.Image != 0;
            if (!Phase.CanRecordFragment(Image) || Pipeline.InputCount ||
                Pipeline.Coverage || (Image && (Pipeline.SampleCount ||
                    Pipeline.VertexMap.SampleCount)))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
        }
        if (!Vertex || (!Pixel && Info.stageCount != 1))
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        if (!Pipeline.Discard && !Pixel)
        {
            // Rasterization can still update depth and stencil. Suppress
            // color outputs, not the entire draw, when there is no PS.
            bool DepthTarget = Phase.Depth.attachment != VK_ATTACHMENT_UNUSED;
            if (Color && (!DepthTarget || Pipeline.AlphaToCoverage))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (DepthTarget)
            {
                Yukari::Trace("Depth rasterization without pixel shader "
                    "colors=%u", Phase.ColorCount);
            }
        }
        if (Pipeline.CoverageInput || Counter)
        {
            constexpr char Mark[] =
                "float4 main() : SV_Target0 { return 1.0f.xxxx; }";
            auto Result = Yukari::CompileCached(Device->Native, Cache,
                Pipeline.CachedOnly, VK_SHADER_STAGE_FRAGMENT_BIT, Mark,
                sizeof(Mark) - 1, Stages.Coverage);
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
        }
        VkPipelineVertexInputStateCreateInfo NoFetch = {};
        auto NativeInfo = Info;
        if (!Color)
        {
            NativeInfo.pColorBlendState = nullptr;
        }
        if (!Pipeline.AttributeMask)
        {
            NativeInfo.pVertexInputState = &NoFetch;
        }
        if (Stages.Stores)
        {
            auto Result = ::CreateVertexWriter(Device, Cache,
                NativeInfo.pVertexInputState, Stages.Stores.Get(), Pipeline);
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
        }
        auto LineRaster = Raster;
        if (Stages.Lines)
        {
            // Vulkan lines are front-facing even though the internal
            // geometry stage emits triangles. Application culling is inert.
            LineRaster.cullMode = VK_CULL_MODE_NONE;
            LineRaster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            NativeInfo.pRasterizationState = &LineRaster;
        }
        return Yukari::CreateGraphicsState(
            Device->Native, NativeInfo, Vertex.Get(), Pixel.Get(), Pipeline,
            Stages);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateGraphicsPipelines(
    VkDevice device,
    VkPipelineCache pipelineCache,
    uint32_t createInfoCount,
    VkGraphicsPipelineCreateInfo const* pCreateInfos,
    VkAllocationCallbacks const* pAllocator,
    VkPipeline* pPipelines)
{
    VkResult Status = VK_SUCCESS;
    for (uint32_t N = 0; N < createInfoCount; ++N)
    {
        pPipelines[N] = VK_NULL_HANDLE;
    }
    for (uint32_t Index = 0; Index < createInfoCount; ++Index)
    {
        auto const& Info = pCreateInfos[Index];
        // No implicit pipeline cache. A no-compile request without a cache
        // cannot succeed, so avoid even translating the SPIR-V.
        bool Cold = !pipelineCache && device->CacheControl && (Info.flags &
            VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT);
        auto Pipeline = Cold ? nullptr : Yukari::Allocate<VkPipeline_T>(
            pAllocator);
        VkResult Result = Cold ? VK_PIPELINE_COMPILE_REQUIRED :
            Pipeline ? ::CreatePipeline(device, pipelineCache, Info, *Pipeline) :
            VK_ERROR_OUT_OF_HOST_MEMORY;
        if (Result != VK_SUCCESS)
        {
            Yukari::Trace("Graphics pipeline result=%d index=%u",
                Result, Index);
            Yukari::Free(Pipeline, pAllocator);
            Status = Result;
            if (pCreateInfos[Index].flags &
                VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT)
            {
                break;
            }
            continue;
        }
        pPipelines[Index] = Yukari::ToHandle<VkPipeline>(Pipeline);
    }
    return Status;
}
