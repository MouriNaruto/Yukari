/*
 * PROJECT:    Yukari
 * FILE:       YukariCore.h
 * PURPOSE:    Internal ICD objects and native device interface
 *
 * LICENSE:    The MIT License
 */

#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif

#include <Windows.h>
#include <dxgi1_2.h>
#include <d3dcommon.h>
#include <wrl/client.h>
#include <vulkan/vk_icd.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <malloc.h>
#include <memory>
#include <mutex>
#include <new>
#include <type_traits>
#include <vector>
#include "ComputeScratch.h"

struct VkDescriptorSet_T;
struct VkImage_T;

namespace Yukari
{
    using Microsoft::WRL::ComPtr;

    constexpr uint32_t ApiVersion = VK_API_VERSION_1_2;
    // Unregistered "YKRI". Replace with the Khronos ID for all backends.
    constexpr VkDriverId DriverId = static_cast<VkDriverId>(0x594b5249);

    enum class ComputeMode
    {
        Unavailable,
        IndependentVertices,
        DirectCompute
    };

    struct CachedShader;
    struct ComputeTemplate;
    struct ComputeTranslation;

    // A Vulkan allocator may immediately reuse a destroyed handle's address.
    inline uint64_t NewCacheIdentity()
    {
        static std::atomic<uint64_t> Serial = 0;
        return Serial.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    uint64_t CacheIdentity(VkPipelineCache Cache);
    constexpr uint32_t CacheEntries = 64;
    constexpr uint32_t RecentEntries = 512;
    constexpr uint32_t MaxQueues = 2;
    constexpr uint32_t QueuePriorities = 2;

    class Submission
    {
    private:
        VkDevice Device;

    public:
        explicit Submission(VkQueue Queue);
        ~Submission();
        Submission(Submission const&) = delete;
        Submission& operator=(Submission const&) = delete;
    };
    constexpr size_t RecentBytes = 64 * 1024 * 1024;

    // One Windows reservation per allocation. The device budget can span
    // many resources; it is not the FL10_0 single-resource size guarantee.
    constexpr uint32_t AllocationLimit = 4096;
    constexpr uint32_t ReservationUnit = 64u * 1024;
    constexpr uint32_t PartBytes = 128u * 1024 * 1024;
    constexpr uint32_t StoragePages = 4;
    constexpr uint32_t MaxStorageBytes = StoragePages * PartBytes;
    constexpr uint32_t MaxResourceBytes = 1u << 31;
    constexpr uint32_t BufferParts = MaxResourceBytes / PartBytes;
    static_assert(MaxResourceBytes % PartBytes == 0);
    static_assert(MaxResourceBytes >= AllocationLimit * ReservationUnit);
    constexpr uint32_t MapAlignment = 64;
    constexpr uint32_t TransferBytes = 1024 * 1024;
    constexpr uint32_t LocalMemory = 0;
    constexpr uint32_t VisibleMemory = 1;
    constexpr uint32_t LazyMemory = 2;
    constexpr uint32_t MemoryTypeCount = 3;

    constexpr uint32_t BindingCount = 12;
    constexpr uint32_t ArrayTextures = 32;
    // Layout slots are independent of per-stage native register indices.
    constexpr uint32_t DescriptorSlots = 1024;
    constexpr uint32_t DynamicSlots = 8 + 4;
    constexpr uint32_t SamplerSlots = 16;
    constexpr uint32_t StorageImages = 12;
    constexpr uint32_t MaxViews = 6;
    constexpr uint32_t ColorSlots = 4;
    constexpr uint32_t InputAttachments = 4;
    constexpr uint32_t FirstAttachment = 64;
    constexpr uint32_t CoverageSlot = FirstAttachment + InputAttachments;
    constexpr uint32_t StorageSlots = BindingCount + StorageImages;
    constexpr uint32_t FirstTexture = StorageSlots;
    constexpr uint32_t PointExtent = 8192;
    constexpr uint32_t PointSlot = 60;
    constexpr uint32_t CheckpointSlot = 61;
    constexpr uint32_t FirstStoragePage = CoverageSlot + 1;
    constexpr uint32_t ExtraPages = StoragePages - 1;
    static_assert(FirstStoragePage + ExtraPages * BindingCount <= 128);

    constexpr uint32_t PageSlot(
        uint32_t Slot,
        uint32_t Page)
    {
        return FirstStoragePage + Slot * ExtraPages + Page - 1;
    }
    constexpr uint32_t SetCount = 4;
    constexpr uint32_t PushBytes = 128;
    constexpr uint32_t PushSlot = 13;
    // All dispatch metadata shares b0. b1..b12 are UBOs, b13 is push.
    constexpr uint32_t FirstUniform = 1;
    constexpr uint32_t ComputeUniforms = PushSlot - FirstUniform;
    static_assert(ComputeUniforms == BindingCount);
    static_assert(StorageSlots <= 32 && StorageSlots % 4 == 0);

    struct StorageSpan
    {
        uint8_t* Data = nullptr;
        uint32_t Bytes = 0;
        uint32_t Extent[4] = {};
        bool Discard = false;
        bool Resident = false;
        VkBuffer Buffer = VK_NULL_HANDLE;
    };

    struct DispatchOrigin
    {
        uint32_t X = 0;
        uint32_t Y = 0;
        uint32_t Z = 0;
    };

    constexpr VkDescriptorType BufferType(VkDescriptorType Type)
    {
        return Type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ?
            VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER :
            Type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC ?
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : Type;
    }

    struct ComputeState
    {
        DispatchOrigin Base;
        uint32_t Dynamic[SetCount][DynamicSlots] = {};
        VkDescriptorSet_T* Sets[SetCount] = {};
        uint8_t Push[PushBytes] = {};
    };

    struct ScalarConstants
    {
        uint32_t Words[32] = {};
    };

    struct DispatchInfo
    {
        uint32_t Groups[3] = {};
        uint32_t OutputMask = 0;
        uint32_t Bytes[StorageSlots] = {};
        ScalarConstants Scalars;
        uint32_t Images[StorageImages][4] = {};
        uint32_t Extent[3] = {};
        uint32_t Writable = 0;
    };

    static_assert(offsetof(DispatchInfo, Scalars) == 7 * 16);
    static_assert(offsetof(DispatchInfo, Images) == 15 * 16);
    static_assert(offsetof(DispatchInfo, Writable) == 28 * 16 - 4);
    static_assert(sizeof(DispatchInfo) == 28 * 16);
    static_assert(sizeof(ScalarConstants) == 8 * 16);

    struct ComputeBindings
    {
        DispatchOrigin Base;
        DispatchInfo Info;
        ComPtr<IUnknown> Uniforms[ComputeUniforms];
        ComPtr<IUnknown> Textures[SamplerSlots];
        ComPtr<IUnknown> Samplers[SamplerSlots];
        ComPtr<IUnknown> PointStates;
        StorageSpan Inputs[StorageSlots];
        StorageSpan Output;
        StorageSpan Additional[StorageSlots - 1];
        // Private sinks for views without a complete typed element.
        uint32_t Partial[2 * StorageSlots] = {};
        uint32_t Masks[StorageSlots] = {};
        uint32_t Passes = 1;
        bool CheckJournal = false;
        bool Chain = false;
        uint8_t const* Push = nullptr;
        std::unique_ptr<uint8_t[]> Snapshot[StorageSlots];
    };

    constexpr uint32_t MaxInvocations = 1024;
    constexpr uint32_t VertexSlots = 32;
    constexpr uint32_t SubgroupWidth = 32;
    constexpr uint32_t SharedBytes = 32 * 1024;
    // Dispatch limits are independent of the number of storage pages.
    constexpr uint32_t MaxGroupCountX = UINT32_MAX / MaxInvocations;
    constexpr uint32_t MaxGroupCountY = 65535;
    constexpr uint32_t MaxGroupCountZ = 65535;
    static_assert(MaxGroupCountX <= UINT32_MAX / MaxInvocations);
    constexpr uint32_t DispatchWidth = 65535;
    // Target batch size, not a Vulkan limit. Keep whole workgroups on
    // D3D10 and whole logical XY planes on D3D11.
    constexpr uint32_t BatchInvocations = 1u << 20;

    constexpr uint32_t ResidentInputBytes = 64u * 1024;

    struct NativeBuffer
    {
        ComPtr<IUnknown> Resource;
        bool Readable = false;
    };

    // Buffer aliases share allocation-relative views. Mapped parts get
    // one view each. Only the submission owner may reset a write watch.
    struct ResidentInput
    {
        ComPtr<IUnknown> View;
        uint32_t Offset = 0;
        uint32_t Bytes = 0;
        DXGI_FORMAT Format = DXGI_FORMAT_UNKNOWN;
        uint64_t Uploaded = 0;
        uint64_t Reused = 0;
    };

    struct SampleSupport
    {
        bool Four[VK_FORMAT_D32_SFLOAT_S8_UINT + 1] = {};
        bool Color = false;
        bool Depth = false;
        bool Integer = false;
        bool Stencil = false;
        bool LinearRG = false;
    };

    struct DeviceOptions
    {
        D3D_FEATURE_LEVEL Level = D3D_FEATURE_LEVEL_10_0;
        bool DisableDirectCompute = false;
        bool GuardPolygonMode = false;
        bool AutomaticPolygonGuard = true;

        uint32_t ShaderModel() const
        {
            return this->Level == D3D_FEATURE_LEVEL_11_0 ? 50u :
                this->Level == D3D_FEATURE_LEVEL_10_1 ? 41u : 40u;
        }

        uint32_t VertexInputs() const
        {
            return this->Level == D3D_FEATURE_LEVEL_10_0 ? 16u : VertexSlots;
        }

        uint32_t GroupSize() const
        {
            return this->Level == D3D_FEATURE_LEVEL_11_0 ?
                MaxInvocations : 768u;
        }

        char const* Profile(VkShaderStageFlagBits Stage) const
        {
            auto Index = this->Level == D3D_FEATURE_LEVEL_11_0 ? 2 :
                this->Level == D3D_FEATURE_LEVEL_10_1 ? 1 : 0;
            constexpr char const* Targets[][3] = {
                { "vs_4_0", "vs_4_1", "vs_5_0" },
                { "gs_4_0", "gs_4_1", "gs_5_0" },
                { "ps_4_0", "ps_4_1", "ps_5_0" },
                { "cs_4_0", "cs_4_1", "cs_5_0" } };
            return Targets[Stage == VK_SHADER_STAGE_VERTEX_BIT ? 0 :
                Stage == VK_SHADER_STAGE_GEOMETRY_BIT ? 1 :
                Stage == VK_SHADER_STAGE_FRAGMENT_BIT ? 2 : 3][Index];
        }
    };

    struct IndexProgram
    {
        ComPtr<IUnknown> Layout;
        ComPtr<IUnknown> Vertex;
        ComPtr<IUnknown> Stream;
    };

    // Entries own immutable snapshots, not application addresses. Replacing
    // an entry never overwrites a buffer still in use by a draw.
    template<
        uint32_t Capacity,
        uint32_t Slots>
    class DrawUploads
    {
    private:
        struct Entry
        {
            ComPtr<IUnknown> Object;
            uint32_t Size = 0;
            uint8_t Data[Capacity];
        };

        Entry m_Entries[Slots];
        uint32_t m_Next = 0;

    public:
        IUnknown* Find(
            void const* Data,
            uint32_t Bytes) const
        {
            if (Bytes && Bytes <= Capacity)
            {
                auto Index = this->m_Next;
                for (uint32_t I = 0; I < Slots; ++I)
                {
                    Index = Index ? Index - 1 : Slots - 1;
                    auto const& Item = this->m_Entries[Index];
                    if (!Item.Size)
                    {
                        break;
                    }
                    if (Item.Size == Bytes && !::memcmp(Item.Data, Data, Bytes))
                    {
                        return Item.Object.Get();
                    }
                }
            }
            return nullptr;
        }

        void Store(
            void const* Data,
            uint32_t Bytes,
            ComPtr<IUnknown> const& Object)
        {
            if (Bytes && Bytes <= Capacity)
            {
                auto& Item = this->m_Entries[this->m_Next];
                ::memcpy(Item.Data, Data, Bytes);
                Item.Size = Bytes;
                Item.Object = Object;
                this->m_Next = (this->m_Next + 1) % Slots;
            }
        }
    };

    struct DrawCache
    {
        DrawUploads<PushBytes, 256> Small;
        DrawUploads<2048, 8> Uniforms;
        DrawUploads<2048, 8> Sampling;
    };

    struct NativeDevice
    {
        DeviceOptions Options;
        SampleSupport Samples;
        ComPtr<IDXGIDevice> Device;
        ComPtr<IUnknown> Commands;
        ComPtr<IUnknown> Event;
        ComPtr<IUnknown> Occlusion;
        ComPtr<IUnknown> Statistics;
        NativeBuffer Scratch;
        NativeBuffer Staging;
        mutable ComputeScratch Workspace;
        uint32_t StagingBytes = TransferBytes;
        bool Bgra = false;
        ComputeMode Compute = ComputeMode::Unavailable;
    };

    struct BackendInfo
    {
        char const* Name;
        char const* DisplayName;
        uint8_t DriverUuidSuffix;
    };

    extern BackendInfo const Backend;

    HRESULT CreateNativeDevice(
        _In_opt_ IDXGIAdapter* Adapter,
        NativeDevice& Native);

    VkResult DiscoverAdapter(VkPhysicalDevice PhysicalDevice);
    VkResult OpenAdapter(
        VkPhysicalDevice PhysicalDevice,
        NativeDevice& Native);

    HINSTANCE GetModuleInstance();
    void Trace(
        char const* Format,
        ...);
    void TraceIdentity(
        char const* Format,
        ...);
    void TraceModule(
        char const* Stage,
        HMODULE Module);
    void TraceModules(char const* Stage);

    template<
        typename Handle,
        typename T>
    Handle ToHandle(T* Object)
    {
#if VK_USE_64_BIT_PTR_DEFINES
        return Object;
#else
        return reinterpret_cast<uintptr_t>(Object);
#endif
    }

    template<
        typename T,
        typename Handle>
    T* FromHandle(Handle Value)
    {
#if VK_USE_64_BIT_PTR_DEFINES
        return Value;
#else
        return reinterpret_cast<T*>(static_cast<uintptr_t>(Value));
#endif
    }

    // On Win32 an array following a pointer-sized header may need stricter
    // alignment than the header. Align both the allocation and the offset.
    template<typename T, typename Tail>
    constexpr size_t TailOffset =
        (sizeof(T) + alignof(Tail) - 1) & ~(alignof(Tail) - 1);

    template<typename Tail, typename T>
    Tail* GetTail(T* Object)
    {
        auto Bytes = reinterpret_cast<uint8_t*>(Object);
        return reinterpret_cast<Tail*>(Bytes + TailOffset<T, Tail>);
    }

    template<typename T, typename Tail = uint8_t>
    T* Allocate(
        VkAllocationCallbacks const* Allocator,
        VkSystemAllocationScope Scope = VK_SYSTEM_ALLOCATION_SCOPE_OBJECT,
        size_t ExtraBytes = 0)
    {
        constexpr size_t Alignment = alignof(T) > alignof(Tail) ?
            alignof(T) : alignof(Tail);
        if (ExtraBytes > SIZE_MAX - TailOffset<T, Tail>)
        {
            return nullptr;
        }
        size_t Bytes = TailOffset<T, Tail> + ExtraBytes;
        void* Storage = Allocator ? Allocator->pfnAllocation(
            Allocator->pUserData,
            Bytes,
            Alignment,
            Scope) :
            ::_aligned_malloc(Bytes, Alignment);
        return Storage ? ::new (Storage) T() : nullptr;
    }

    template<typename T>
    void Free(
        T* Object,
        VkAllocationCallbacks const* Allocator)
    {
        if (!Object)
        {
            return;
        }
        Object->~T();
        if (Allocator)
        {
            Allocator->pfnFree(Allocator->pUserData, Object);
        }
        else
        {
            ::_aligned_free(Object);
        }
    }
}

struct VkPhysicalDevice_T
{
    VK_LOADER_DATA Dispatch = {};
    Yukari::DeviceOptions Options;
    uint32_t RequestedApi = VK_API_VERSION_1_0;
    Yukari::ComPtr<IDXGIAdapter> Adapter;
    DXGI_ADAPTER_DESC Description = {};
    VkDeviceSize HeapBytes = Yukari::MaxResourceBytes;
    Yukari::SampleSupport Samples;
    char Name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE] = {};
    bool IdentityKnown = false;
    bool Bgra = false;
    Yukari::ComputeMode Compute = Yukari::ComputeMode::Unavailable;
};

struct VkInstance_T
{
    VK_LOADER_DATA Dispatch = {};
    VkPhysicalDevice_T PhysicalDevice;
    bool Properties2 = false;
    bool DeviceGroups = false;
    bool Surface = false;
    bool Win32 = false;
};

namespace Yukari
{
    struct QueueWork;
    VkResult Resume(VkDevice Device);
    void DropWork(VkDevice Device);
}

struct VkQueue_T
{
    VK_LOADER_DATA Dispatch = {};
    VkDevice Device = nullptr;
    uint32_t Index = 0;
    uint32_t Priority = 0;
    Yukari::QueueWork* First = nullptr;
    Yukari::QueueWork* Last = nullptr;
    std::atomic<bool> Pending = false;
};

struct VkDevice_T
{
    VK_LOADER_DATA Dispatch = {};
    VkQueue_T Queues[Yukari::MaxQueues];
    uint32_t QueueCount = 0;
    // Separate queue handles share one synchronous immediate context.
    std::mutex SubmissionMutex;
    std::mutex CommandMutex;
    std::condition_variable Available;
    uint32_t Waiting[Yukari::QueuePriorities] = {};
    bool Busy = false;
    bool YieldToLow = false;
    VkPhysicalDevice PhysicalDevice = nullptr;
    Yukari::NativeDevice Native;
    // Coalesce same-source compilations before the cache lookup. Do not
    // hold the submission gate while creating pipelines.
    std::mutex ComputeMutex;
    Yukari::ComputePrograms Programs;
    std::shared_ptr<Yukari::ComputeTemplate> LastCompute;
    std::shared_ptr<Yukari::ComputeTranslation> Translations[128];
    uint32_t NextTranslation = 0;
    std::mutex CacheMutex;
    uint64_t FirstTicket = 1;
    uint64_t NextTicket = 0;
    size_t CachedBytes = 0;
    std::shared_ptr<Yukari::CachedShader> Recent[Yukari::RecentEntries];
    // Internal transfer shaders are protected by the submission gate.
    Yukari::ComPtr<ID3DBlob> TransferVertex;
    Yukari::ComPtr<ID3DBlob> TransferColor[2][3];
    Yukari::ComPtr<ID3DBlob> TransferDepth;
    Yukari::ComPtr<ID3DBlob> TransferSwizzle;
    Yukari::ComPtr<ID3DBlob> TransferClear[4];
    Yukari::ComPtr<ID3DBlob> ExponentClear;
    Yukari::ComPtr<ID3DBlob> PackedColors[3][8];
    Yukari::ComPtr<ID3DBlob> DecodeEtc[10];
    Yukari::ComPtr<ID3DBlob> TransferResolve[3];
    Yukari::ComPtr<ID3DBlob> TransferSamples[3];
    Yukari::ComPtr<ID3DBlob> StencilRead[2];
    Yukari::ComPtr<ID3DBlob> DepthSamples;
    Yukari::ComPtr<ID3DBlob> StencilWrite;
    Yukari::ComPtr<ID3DBlob> DepthStencilBlit[2];
    Yukari::ComPtr<ID3DBlob> DepthStencilResolve[2];
    Yukari::ComPtr<ID3DBlob> IndexVertex;
    Yukari::IndexProgram WidenIndices;
    Yukari::ComPtr<ID3DBlob> ListVertex[3][2];
    // Only the submission owner prepares native draw inputs.
    std::unique_ptr<Yukari::DrawCache> Draws;
    bool Swapchain = false;
    bool MirrorClamp = false;
    bool Multiview = false;
    bool Storage16 = false;
    bool RenderPass2 = false;
    bool ImagelessFramebuffer = false;
    bool SeparateDepthStencilLayouts = false;
    bool DrawCountExtension = false;
    bool DrawIndirectCount = false;
    bool HostResetExtension = false;
    bool HostQueryReset = false;
    bool TimelineExtension = false;
    bool TimelineSemaphore = false;
    bool Robust = false;
    bool IndependentBlend = false;
    bool CubeArrays = false;
    bool CacheControl = false;
    std::atomic<bool> Lost = false;
    std::atomic<uint32_t> AllocationCount = 0;
    std::atomic<VkDeviceSize> AllocatedBytes = 0;
    std::atomic<VkDeviceSize> RetiredBytes = 0;

    void FlushRetired();
};

struct VkDeviceMemory_T
{
    VkDevice Device = nullptr;
    VkBuffer DedicatedBuffer = VK_NULL_HANDLE;
    VkImage DedicatedImage = VK_NULL_HANDLE;
    Yukari::NativeBuffer Parts[Yukari::BufferParts];
    Yukari::ResidentInput Inputs[Yukari::BufferParts];
    bool WriteWatch = false;
    uint8_t* Host = nullptr;
    uint32_t Size = 0;
    uint32_t Reserved = 0;
    uint32_t MapBegin = 0;
    uint32_t MapEnd = 0;
    bool HostVisible = false;
    bool Lazy = false;
    std::mutex ImageMutex;
    std::vector<std::weak_ptr<VkImage_T[]>> ImageAliases;

    // With serialized execution only one side can be newer. The range
    // includes any unchanged bytes between consecutive partial writes.
    enum class Owner
    {
        Current,
        Native,
        Mirror
    };
    Owner Latest = Owner::Current;
    uint32_t First = 0;
    uint32_t End = 0;

    void MarkWritten(
        Owner Side,
        uint32_t Offset,
        uint32_t Bytes);
    VkResult AccessMirror(
        uint32_t Offset = 0,
        uint32_t WriteBytes = 0);
    void AccessNative(
        uint32_t Offset = 0,
        uint32_t OverwriteBytes = 0);
    ~VkDeviceMemory_T();
};

struct VkBuffer_T
{
    VkDevice Device = nullptr;
    VkDeviceMemory_T* Memory = nullptr;
    VkBufferUsageFlags Usage = 0;
    uint32_t Offset = 0;
    uint32_t Size = 0;

    bool Contains(VkDeviceSize Begin, VkDeviceSize Bytes) const
    {
        return this->Memory && Begin < this->Size && Bytes &&
            Bytes <= this->Size - Begin;
    }
};

struct VkFence_T
{
    std::atomic<bool> Signaled = false;
};

struct VkEvent_T
{
    std::atomic<bool> Set = false;
};

struct VkSemaphore_T
{
    bool Timeline = false;
    std::atomic<uint64_t> Value = 0;
};

namespace Yukari
{
    struct ResourceSlot
    {
        uint32_t Set = 0;
        // Index in the sorted layout, not the sparse API binding number.
        uint32_t Binding = 0;
        uint32_t Element = 0;
        // One-based index into the compute pipeline's word image formats.
        uint32_t Image = 0;
        // Address a scalar SSBO as individual 16-bit elements.
        bool Half = false;
    };
}

// Pipeline layouts have inline storage. A descriptor set instead snapshots
// just the populated layout into its own allocation, independent of the
// lifetime of the original layout and the caller's immutable sampler array.
template<bool Packed>
struct YukariDescriptorLayout
{
    template<typename T>
    using Fields = std::conditional_t<Packed, T*, T[Yukari::DescriptorSlots]>;

    Fields<VkDescriptorSetLayoutBinding> Bindings = {};
    Fields<VkSampler> Immutable = {};
    Fields<uint32_t> FirstSlot = {};
    Fields<uint32_t> DynamicBase = {};
    uint32_t Count = 0;

    uint32_t Offset(uint32_t Binding, uint32_t Element,
        uint32_t const* Offsets) const
    {
        auto Type = this->Bindings[Binding].descriptorType;
        return Type == Yukari::BufferType(Type) ? 0 :
            Offsets[this->DynamicBase[Binding] + Element];
    }

    uint32_t Index(uint32_t Binding) const
    {
        for (uint32_t N = 0; N < this->Count; ++N)
        {
            if (this->Bindings[N].binding == Binding)
            {
                return N;
            }
        }
        return Yukari::DescriptorSlots;
    }

    // Return the next populated descriptor, skipping empty bindings.
    bool Next(uint32_t& Binding, uint32_t& Element, uint32_t& Slot,
        VkDescriptorType* Type = nullptr) const
    {
        auto N = this->Index(Binding);
        if (N >= this->Count || Element >= this->Bindings[N].descriptorCount)
        {
            return false;
        }
        Slot = this->FirstSlot[N] + Element;
        if (Type)
        {
            *Type = this->Bindings[N].descriptorType;
        }
        if (++Element == this->Bindings[N].descriptorCount)
        {
            Element = 0;
            Binding = N + 1 < this->Count ? this->Bindings[N + 1].binding :
                UINT32_MAX;
        }
        return true;
    }
};

struct VkDescriptorSetLayout_T : YukariDescriptorLayout<false>
{
};

struct VkPipelineLayout_T
{
    uint64_t Identity = Yukari::NewCacheIdentity();
    VkDevice Device = nullptr;
    VkDescriptorSetLayout_T Sets[Yukari::SetCount];
    VkShaderStageFlags PushStages = 0;
    VkShaderStageFlags Visibility[Yukari::PushBytes / 4] = {};
};

namespace Yukari
{
    // Descriptor sets are shared, native registers are stage-local.
    struct StageMap
    {
        uint32_t UniformCount = 0;
        uint32_t SampleCount = 0;
        ResourceSlot Uniforms[BindingCount];
        ResourceSlot Samples[SamplerSlots];
        VkImageViewType Dimensions[SamplerSlots] = {};
        VkFormat SampleFormats[SamplerSlots] = {};
        uint32_t PointMask = 0;
        uint32_t CoordinateMask = 0;
        bool ViewTable = false;
        uint64_t FaceViews = 0;
        uint64_t SamplePlanes = 0;
        bool SingleLevel = false;
        uint32_t Multisampled = 0;
        uint32_t PairedEnd = 0;
        uint32_t SeparateImages = 0;
        uint32_t SamplerCount = 0;
        ResourceSlot Samplers[SamplerSlots];
        uint32_t ArrayBase[SamplerSlots] = {};
        uint32_t ArrayLength[SamplerSlots] = {};
        uint32_t ArrayCount = 0;
    };
}

struct VkPipeline_T : Yukari::StageMap
{
    Yukari::StageMap VertexMap;
    Yukari::ComPtr<IUnknown> PixelShader;
    Yukari::ComPtr<IUnknown> InputLayout;
    Yukari::ComPtr<IUnknown> Rasterizer;
    Yukari::ComPtr<IUnknown> FaceRasterizers[2];
    Yukari::ComPtr<IUnknown> DepthState;
    Yukari::ComPtr<IUnknown> BlendState;
    VkPipelineColorBlendAttachmentState Blends[Yukari::ColorSlots] = {};
    uint32_t BlendTargets = 0;
    bool Blending = false;
    float BlendConstants[4] = {};
    bool DynamicBlend = false;
    bool ReplicateAlpha = false;
    bool SeparateAlpha = false;
    VkViewport Viewport = {};
    VkRect2D Scissor = {};
    uint32_t Stride[Yukari::VertexSlots] = {};
    bool InstanceRate[Yukari::VertexSlots] = {};
    uint32_t AttributeEnd[Yukari::VertexSlots] = {};
    uint32_t AttributeMask = 0;
    uint32_t AttributeBinding[Yukari::VertexSlots] = {};
    uint32_t AttributeOffset[Yukari::VertexSlots] = {};
    uint32_t BgraInputs = 0;
    uint32_t Subpass = 0;
    uint32_t ViewMask = 0;
    uint32_t LoadCount = 0;
    bool AlphaToCoverage = false;
    bool Coverage = false;
    bool CoverageInput = false;
    Yukari::ComPtr<IUnknown> CoverageShader;
    Yukari::ComPtr<IUnknown> LineGeometry;
    Yukari::ResourceSlot Loads[Yukari::InputAttachments];
    bool Strip = false;
    bool PrimitiveRestart = false;
    bool VertexBase = false;
    bool SplitInstances = false;
    bool DynamicPolygonMode = false;
    bool Discard = false;
    bool CachedOnly = false;
    VkPrimitiveTopology Topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    uint32_t SampleMask = UINT32_MAX;
    VkSampleCountFlagBits RasterSamples = VK_SAMPLE_COUNT_1_BIT;
    VkStencilOpState Stencil[2] = {};
    bool StencilTest = false;
    bool DynamicReference = false;
    bool DynamicReadMask = false;
    bool DynamicWriteMask = false;
    bool DynamicBias = false;
    bool ViewportDirections = false;
    bool DynamicViewport = false;
    bool DynamicScissor = false;
    Yukari::ComPtr<IUnknown> Shader;
    uint32_t CaptureIndex = UINT32_MAX;
    uint32_t InvocationLimit = 768;
    uint32_t LocalSizeX = 0;
    uint32_t LocalSizeY = 0;
    uint32_t LocalSizeZ = 1;
    bool DispatchBase = false;
    bool GlobalId = false;
    bool LinearOutput = false;
    bool GroupId = false;
    bool LocalId = false;
    bool LocalIndex = false;
    bool Storage = false;
    bool ImageOutput = false;
    uint32_t WordImages = 0;
    VkFormat ImageFormats[Yukari::StorageImages] = {};
    VkImageViewType ImageTypes[Yukari::StorageImages] = {};
    Yukari::ResourceSlot Queries[Yukari::StorageImages];
    bool PackedColorOutput = false;
    bool VolumeOutput = false;
    bool TexelOutput = false;
    bool RowOutput = false;
    Yukari::ResourceSlot Output;
    uint32_t InputCount = 0;
    Yukari::ResourceSlot Inputs[Yukari::StorageSlots];
    bool ComputePush = false;
    bool GroupCount = false;
    bool GroupPhases = false;
    uint32_t SubgroupWorkers = 1;
    uint32_t SubgroupThreads = 1;
    bool IndependentTile = false;
    // SM5 can update several independent views in one physical dispatch.
    // Aliased descriptors are not known until submission.
    bool NativeGroups = false;
    bool NativeSharedAtomics = false;
    std::shared_ptr<VkPipeline_T> Replay;
    std::shared_ptr<VkPipeline_T> FragmentWriter;
    uint32_t FragmentCounter = UINT32_MAX;
    std::shared_ptr<VkPipeline_T> VertexWriter;
    uint32_t VertexOffset = 0;
    uint32_t VertexWords = 0;
    uint32_t SharedRows = 0;
    uint32_t CheckpointWords = 0;
    uint32_t PrivateWords = 0;
    bool HalfPairs = false;
    bool Ordered = false;
    bool Paired = false;
    uint32_t OrderedBatch = 0;
    uint32_t JournalBytes = 0;
    uint32_t HalfFeedback = 0;
    bool SparseJournal = false;
    bool PartitionJournal = false;
    bool CanStripe = false;
    uint32_t Workers = 0;
    bool BufferInfo = false;
    Yukari::ScalarConstants Scalars;
    bool MaskedStores = false;
    uint32_t ProducerMask = 0;
    uint32_t SnapshotWriters[Yukari::StorageSlots] = {};
    struct StoreGuard
    {
        uint32_t Offset = 0;
        uint32_t Values = 0;
    };
    StoreGuard Guards[Yukari::StorageSlots] = {};
    uint32_t AliasCount = 0;
    Yukari::ResourceSlot Aliases[Yukari::StorageSlots];
    uint32_t Lanes = 1;
    uint32_t ScatterLimit = 0;
    uint32_t PointBound = 0;
    bool SliceLanes = false;
    uint32_t StreamParts = 1;
    Yukari::ComPtr<IUnknown> Geometry;
    Yukari::ComPtr<IUnknown> Expand;
    Yukari::ComPtr<IUnknown> Pack;

    uint32_t LinearBytes(
        Yukari::ComputeBindings const& Bindings,
        uint32_t Capacity) const
    {
        auto Groups = Bindings.Info.Groups;
        if (!this->LinearOutput || Bindings.Base.X ||
            Groups[1] != 1 || Groups[2] != 1 ||
            Groups[0] > Capacity / 4 / this->LocalSizeX)
        {
            return 0;
        }
        return Groups[0] * this->LocalSizeX * 4;
    }
};

namespace Yukari
{
    constexpr VkPipelineCreateFlags ControlFlags =
        VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT |
        VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;

    VkResult ConsumeSemaphores(
        uint32_t Count,
        VkSemaphore const* Semaphores);

    VkResult SignalSemaphore(VkSemaphore Semaphore);

    // Publish only after completing the work that precedes this signal.
    // Queue and host signals are serialized by the submission gate.
    VkResult SignalTimeline(
        VkDevice Device,
        VkSemaphore_T& Semaphore,
        uint64_t Value);

    VkResult CompileShader(
        NativeDevice const& Native,
        VkShaderStageFlagBits Stage,
        VkPipeline_T const& Pipeline,
        _In_reads_bytes_(Length) char const* Source,
        _In_ size_t Length,
        ComPtr<ID3DBlob>& Code);

    // Creation-time context only. The cache can be destroyed immediately
    // after pipeline creation, so never store its handle on the pipeline.
    struct ComputeCompiler
    {
        VkDevice Device;
        VkPipelineCache Cache;
        bool CachedOnly;

        VkResult Compile(
            VkShaderStageFlagBits Stage,
            VkPipeline_T const& Pipeline,
            char const* Source,
            size_t Length,
            ComPtr<ID3DBlob>& Code) const;
    };

    VkResult CreateComputeShader(
        ComputeCompiler const& Compiler,
        _In_reads_bytes_(Length) char const* Source,
        _In_ size_t Length,
        VkPipeline_T& Pipeline);

    VkResult Dispatch(
        NativeDevice const& Native,
        VkPipeline_T const& Pipeline,
        ComputeBindings const& Bindings,
        _In_ uint32_t X,
        _In_ uint32_t Y,
        _In_ uint32_t Z);

    struct OutputWindow
    {
        StorageSpan Payload;
        uint32_t FirstElement = 0;
        uint32_t FirstGroup = 0;
        bool Overwrite = false;
        bool Multiple = false;
        NativeBuffer* Result = nullptr;
    };

    VkResult DispatchWindow(
        NativeDevice const& Native,
        VkPipeline_T const& Pipeline,
        ComputeBindings const& Bindings,
        OutputWindow const& Window,
        _In_ uint32_t X,
        _In_ uint32_t Y,
        _In_ uint32_t Z);

    // A DMA often finishes well before a Windows scheduler tick. For longer
    // waits DXGI can wake the caller without changing the timer resolution.
    // Always recheck the actual D3D query before reporting completion.
    class CompletionWait
    {
    private:
        using Clock = std::chrono::steady_clock;
        Clock::time_point m_Start = Clock::now();
        bool m_Queued = false;

    public:
        bool Continue(_In_ IUnknown* Device)
        {
            using std::chrono::milliseconds;
            auto Elapsed = Clock::now() - this->m_Start;
            if (Elapsed < std::chrono::microseconds(750))
            {
                ::SwitchToThread();
                return true;
            }
            if (!this->m_Queued)
            {
                this->m_Queued = true;
                ComPtr<IDXGIDevice2> Queue;
                if (SUCCEEDED(Device->QueryInterface(IID_PPV_ARGS(&Queue))))
                {
                    HANDLE Event = ::CreateEventW(
                        nullptr, FALSE, FALSE, nullptr);
                    if (Event)
                    {
                        HRESULT Result = Queue->EnqueueSetEvent(Event);
                        if (SUCCEEDED(Result))
                        {
                            auto Left = std::chrono::duration_cast<milliseconds>(
                                this->m_Start + std::chrono::seconds(10) -
                                Clock::now());
                            bool Ready = Left.count() > 0 &&
                                ::WaitForSingleObject(Event,
                                    static_cast<DWORD>(Left.count())) ==
                                WAIT_OBJECT_0;
                            ::CloseHandle(Event);
                            return Ready;
                        }
                        ::CloseHandle(Event);
                    }
                }
            }
            // Without a DXGI event a one-millisecond sleep may cost a
            // full scheduler tick. Yield a little longer for short batches.
            if (Elapsed < milliseconds(4))
            {
                ::SwitchToThread();
            }
            else
            {
                ::Sleep(1);
            }
            return Clock::now() - this->m_Start < std::chrono::seconds(10);
        }
    };

    VkResult Complete(
        NativeDevice const& Native,
        bool Submitted = false);
    void FlushReleases(NativeDevice const& Native);

    VkResult CreateBuffer(
        NativeDevice const& Native,
        _In_ uint32_t Bytes,
        _In_ bool Staging,
        NativeBuffer& Buffer,
        _In_ bool Geometry = false);

    void Upload(
        NativeDevice const& Native,
        NativeBuffer const& Destination,
        _In_ uint32_t Offset,
        _In_ uint32_t Bytes,
        _In_reads_bytes_(Bytes) void const* Data);

    void Copy(
        NativeDevice const& Native,
        NativeBuffer const& Source,
        _In_ uint32_t SourceOffset,
        NativeBuffer const& Destination,
        _In_ uint32_t DestinationOffset,
        _In_ uint32_t Bytes);

    VkResult ReadStaging(
        NativeDevice const& Native,
        _In_ uint32_t Bytes,
        _Out_writes_bytes_(Bytes) void* Data);

    struct Transfer
    {
        VkDeviceMemory_T* Source = nullptr;
        VkDeviceMemory_T* Destination = nullptr;
        uint32_t SourceOffset = 0;
        uint32_t DestinationOffset = 0;
        uint32_t Bytes = 0;
        uint32_t Pattern = 0;
        void const* Update = nullptr;

        VkResult Execute(NativeDevice const& Native) const;
    };
}

static_assert(offsetof(VkInstance_T, Dispatch) == 0);
static_assert(offsetof(VkPhysicalDevice_T, Dispatch) == 0);
static_assert(offsetof(VkDevice_T, Dispatch) == 0);
static_assert(offsetof(VkQueue_T, Dispatch) == 0);
