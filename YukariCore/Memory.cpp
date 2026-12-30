/*
 * PROJECT:    Yukari
 * FILE:       Memory.cpp
 * PURPOSE:    Coherent host mappings and transfer buffer bindings
 *
 * LICENSE:    The MIT License
 */

#include "YukariCore.h"
#include <algorithm>

namespace
{
    uint32_t BufferBytes(uint32_t Size)
    {
        return (Size + 3u) & ~3u;
    }

    // Reserve complete four-word rows for SM4 storage views. Padding
    // belongs to the allocation, never the descriptor, transfer or shader
    // bounds. Individual words remain addressable at four-byte offsets.
    uint32_t BindingBytes(VkBuffer_T const& Buffer)
    {
        auto Mask = Buffer.Usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT ?
            15u : 3u;
        return (Buffer.Size + Mask) & ~Mask;
    }

    VkResult CheckMappings(
        VkDevice Device,
        uint32_t Count,
        VkMappedMemoryRange const* Ranges)
    {
        if (Device->Lost)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        for (uint32_t Index = 0; Index < Count; ++Index)
        {
            VkMappedMemoryRange const& Range = Ranges[Index];
            auto Memory = Yukari::FromHandle<VkDeviceMemory_T>(Range.memory);
            if (!Memory || Memory->Device != Device ||
                Range.offset < Memory->MapBegin ||
                Range.offset >= Memory->MapEnd || !Range.size ||
                (Range.size != VK_WHOLE_SIZE &&
                    Range.size > Memory->MapEnd - Range.offset))
            {
                return VK_ERROR_MEMORY_MAP_FAILED;
            }
        }
        return VK_SUCCESS;
    }
}

VkDeviceMemory_T::~VkDeviceMemory_T()
{
    for (auto& Input : this->Inputs)
    {
        if (Input.Uploaded || Input.Reused)
        {
            Yukari::Trace(
                "Resident input visible=%u uploaded=%llu reused=%llu",
                this->HostVisible ? 1u : 0u,
                Input.Uploaded,
                Input.Reused);
        }
        Input.View.Reset();
    }
    if (this->Host)
    {
        if (!::VirtualFree(this->Host, 0, MEM_RELEASE))
        {
            Yukari::Trace("Allocation release failed: %lu", ::GetLastError());
        }
        else if (this->MapEnd)
        {
            Yukari::Trace("Implicit unmap offset=%u end=%u",
                this->MapBegin, this->MapEnd);
        }
    }
    if (this->Device)
    {
        for (auto& Part : this->Parts)
        {
            Part.Resource.Reset();
        }
        this->Device->AllocatedBytes -= this->Reserved;
        --this->Device->AllocationCount;
        if (this->Size)
        {
            // A sequence of mapped allocations may never submit GPU work.
            // D3D can retain released resources until the next context flush.
            if ((this->Device->RetiredBytes += this->Size) >= Yukari::PartBytes)
            {
                std::lock_guard<std::mutex> Lock(this->Device->SubmissionMutex);
                if (!this->Device->Busy)
                {
                    this->Device->FlushRetired();
                }
            }
            Yukari::Trace("Free allocation bytes=%u reserved=%u",
                this->Size, this->Reserved);
        }
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(
    VkDevice device,
    VkMemoryAllocateInfo const* pAllocateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkDeviceMemory* pMemory)
{
    *pMemory = VK_NULL_HANDLE;
    if (device->Lost)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    if (pAllocateInfo->memoryTypeIndex >= Yukari::MemoryTypeCount ||
        !pAllocateInfo->allocationSize ||
        pAllocateInfo->allocationSize > Yukari::MaxResourceBytes)
    {
        Yukari::Trace("Allocation rejected bytes=%llu",
            pAllocateInfo->allocationSize);
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    VkBuffer Buffer = VK_NULL_HANDLE;
    VkImage Image = VK_NULL_HANDLE;
    auto Next = static_cast<VkBaseInStructure const*>(pAllocateInfo->pNext);
    for (; Next; Next = Next->pNext)
    {
        if (Next->sType == VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO)
        {
            auto Info = reinterpret_cast<VkMemoryAllocateFlagsInfo const*>(
                Next);
            if (Info->flags & VK_MEMORY_ALLOCATE_DEVICE_MASK_BIT)
            {
                Yukari::Trace("Allocation device mask=%u", Info->deviceMask);
            }
        }
        if (Next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO)
        {
            auto Info = reinterpret_cast<VkMemoryDedicatedAllocateInfo const*>(
                Next);
            Buffer = Info->buffer;
            Image = Info->image;
        }
        if (Next->sType == VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO)
        {
            auto Info = reinterpret_cast<VkExportMemoryAllocateInfo const*>(
                Next);
            if (Info->handleTypes)
            {
                return VK_ERROR_INVALID_EXTERNAL_HANDLE;
            }
            Yukari::Trace("Memory export handleTypes=0");
        }
    }
    if (Buffer || Image)
    {
        if (Buffer && Image)
        {
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        VkMemoryRequirements Requirements = {};
        if (Buffer)
        {
            ::vkGetBufferMemoryRequirements(device, Buffer, &Requirements);
        }
        else
        {
            ::vkGetImageMemoryRequirements(device, Image, &Requirements);
        }
        if (pAllocateInfo->allocationSize < Requirements.size ||
            !(Requirements.memoryTypeBits &
                (1u << pAllocateInfo->memoryTypeIndex)))
        {
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
    }
    auto Memory = Yukari::Allocate<VkDeviceMemory_T>(pAllocator);
    if (!Memory)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    if (++device->AllocationCount > Yukari::AllocationLimit)
    {
        --device->AllocationCount;
        Yukari::Free(Memory, pAllocator);
        return VK_ERROR_TOO_MANY_OBJECTS;
    }
    Memory->Device = device;
    Memory->HostVisible = pAllocateInfo->memoryTypeIndex == Yukari::VisibleMemory;
    uint32_t Size = static_cast<uint32_t>(pAllocateInfo->allocationSize);
    constexpr uint32_t Mask = Yukari::ReservationUnit - 1;
    uint32_t Reserved = (Size + Mask) & ~Mask;
    VkDeviceSize Used = device->AllocatedBytes;
    do
    {
        if (Reserved > device->PhysicalDevice->HeapBytes - Used)
        {
            Yukari::Trace("Heap allocation rejected bytes=%u total=%u",
                Reserved, Used);
            Yukari::Free(Memory, pAllocator);
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
    } while (!device->AllocatedBytes.compare_exchange_weak(
        Used, Used + Reserved));

    // Charge address space at reservation granularity. Commit only the
    // requested pages and keep the native buffer and bindings tightly sized.
    Memory->Reserved = Reserved;
    if (Memory->HostVisible && Size >= Yukari::ResidentInputBytes)
    {
        Memory->Host = static_cast<uint8_t*>(::VirtualAlloc(
            nullptr,
            Reserved,
            MEM_RESERVE | MEM_WRITE_WATCH,
            PAGE_READWRITE));
        Memory->WriteWatch = Memory->Host != nullptr;
    }
    if (!Memory->Host)
    {
        Memory->Host = static_cast<uint8_t*>(::VirtualAlloc(
            nullptr,
            Reserved,
            MEM_RESERVE,
            PAGE_READWRITE));
    }
    // A lazily allocated type can back only transient attachments. Keep
    // the reservation and budget charge, but defer commitment until bind.
    // No buffer can use this allocation, so it needs no native buffers.
    Memory->Lazy = pAllocateInfo->memoryTypeIndex == Yukari::LazyMemory;
    if (!Memory->Host || (!Memory->Lazy && !::VirtualAlloc(
        Memory->Host, Size, MEM_COMMIT, PAGE_READWRITE)))
    {
        Yukari::Free(Memory, pAllocator);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    // A linear mapping spans multiple native buffers. Publish the handle
    // only after every part is backed, including the last partial part.
    constexpr auto Step = Yukari::PartBytes;
    for (uint32_t At = 0; !Memory->Lazy && At < Size; At += Step)
    {
        auto Bytes = ::BufferBytes(std::min(Size - At, Step));
        auto Result = Yukari::CreateBuffer(device->Native, Bytes, false,
            Memory->Parts[At / Step], !Memory->HostVisible && Size <= Step);
        if (Result != VK_SUCCESS)
        {
            Yukari::Free(Memory, pAllocator);
            return Result;
        }
        if (Size > Step)
        {
            Yukari::Trace("Native part offset=%u bytes=%u", At, Bytes);
        }
    }
    Memory->Size = Size;
    Memory->DedicatedBuffer = Buffer;
    Memory->DedicatedImage = Image;
    if (Buffer || Image)
    {
        Yukari::Trace("Dedicated %s allocation bytes=%u type=%u",
            Buffer ? "buffer" : "image", Size, pAllocateInfo->memoryTypeIndex);
    }
    Yukari::Trace("Native allocation bytes=%u reserved=%u total=%llu type=%u",
        Size, Reserved, Used + Reserved, pAllocateInfo->memoryTypeIndex);
    *pMemory = Yukari::ToHandle<VkDeviceMemory>(Memory);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkFreeMemory(
    VkDevice device,
    VkDeviceMemory memory,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(Yukari::FromHandle<VkDeviceMemory_T>(memory), pAllocator);
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceMemoryCommitment(
    VkDevice device,
    VkDeviceMemory memory,
    VkDeviceSize* pCommittedMemoryInBytes)
{
    UNREFERENCED_PARAMETER(device);
    auto Memory = Yukari::FromHandle<VkDeviceMemory_T>(memory);
    std::lock_guard<std::mutex> Lock(Memory->ImageMutex);
    // Count committed pages once even with overlapping bindings. The last
    // page's alignment padding does not belong to the Vulkan allocation.
    SIZE_T Total = 0;
    for (SIZE_T At = 0; At < Memory->Size;)
    {
        MEMORY_BASIC_INFORMATION Region = {};
        if (!::VirtualQuery(Memory->Host + At, &Region, sizeof(Region)))
        {
            Yukari::Trace("Commitment query failed: %lu", ::GetLastError());
            *pCommittedMemoryInBytes = Memory->Size;
            return;
        }
        auto Bytes = std::min<SIZE_T>(Memory->Size - At, Region.RegionSize);
        if (Region.State == MEM_COMMIT)
        {
            Total += Bytes;
        }
        At += Bytes;
    }
    *pCommittedMemoryInBytes = Total;
    Yukari::Trace("Memory commitment bytes=%zu size=%u", Total, Memory->Size);
}

VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory(
    VkDevice device,
    VkDeviceMemory memory,
    VkDeviceSize offset,
    VkDeviceSize size,
    VkMemoryMapFlags flags,
    void** ppData)
{
    *ppData = nullptr;
    auto Memory = Yukari::FromHandle<VkDeviceMemory_T>(memory);
    if (!Memory || Memory->Device != device || !Memory->HostVisible ||
        flags || Memory->MapEnd || offset >= Memory->Size || !size ||
        (size != VK_WHOLE_SIZE && size > Memory->Size - offset))
    {
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    Memory->MapBegin = static_cast<uint32_t>(offset);
    Memory->MapEnd = size == VK_WHOLE_SIZE ? Memory->Size :
        static_cast<uint32_t>(offset + size);
    *ppData = Memory->Host + Memory->MapBegin;
    Yukari::Trace("Map offset=%u end=%u", Memory->MapBegin, Memory->MapEnd);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkUnmapMemory(
    VkDevice device,
    VkDeviceMemory memory)
{
    UNREFERENCED_PARAMETER(device);
    auto Memory = Yukari::FromHandle<VkDeviceMemory_T>(memory);
    Memory->MapBegin = 0;
    Memory->MapEnd = 0;
}

// Only the coherent type can be mapped. Its transfers upload source ranges
// and publish every destination range before signaling completion.
VKAPI_ATTR VkResult VKAPI_CALL vkFlushMappedMemoryRanges(
    VkDevice device,
    uint32_t memoryRangeCount,
    VkMappedMemoryRange const* pMemoryRanges)
{
    return ::CheckMappings(device, memoryRangeCount, pMemoryRanges);
}

VKAPI_ATTR VkResult VKAPI_CALL vkInvalidateMappedMemoryRanges(
    VkDevice device,
    uint32_t memoryRangeCount,
    VkMappedMemoryRange const* pMemoryRanges)
{
    return ::CheckMappings(device, memoryRangeCount, pMemoryRanges);
}

// These core entry points require features that cannot be enabled here.
// Neither a host mapping nor an offset in a buffer part is a device address.
VKAPI_ATTR VkDeviceAddress VKAPI_CALL vkGetBufferDeviceAddress(
    VkDevice device,
    VkBufferDeviceAddressInfo const* pInfo)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(pInfo);
    return 0;
}

VKAPI_ATTR uint64_t VKAPI_CALL vkGetBufferOpaqueCaptureAddress(
    VkDevice device,
    VkBufferDeviceAddressInfo const* pInfo)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(pInfo);
    return 0;
}

VKAPI_ATTR uint64_t VKAPI_CALL vkGetDeviceMemoryOpaqueCaptureAddress(
    VkDevice device,
    VkDeviceMemoryOpaqueCaptureAddressInfo const* pInfo)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(pInfo);
    return 0;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(
    VkDevice device,
    VkBufferCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkBuffer* pBuffer)
{
    *pBuffer = VK_NULL_HANDLE;
    // Capture streams, counters and conditional predicates are ordinary
    // byte buffers for allocation, binding and transfer. Their usage bits
    // do not enable any extension commands or device addresses.
    constexpr VkBufferUsageFlags Supported =
        VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT |
        VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT |
        VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT |
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
        VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
        VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    auto Usage = pCreateInfo->usage;
    auto Extra = Usage & ~Supported;
    // Some clients include extension-only flags on ordinary mesh buffers
    // even though neither extension is enabled. Retain the original usage
    // and allocate the real buffer. No device address, capture/replay or
    // acceleration structure operation is exposed by this ICD.
    constexpr VkBufferUsageFlags Unenabled =
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (Extra && !(Extra & ~Unenabled) && (Usage &
        (VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT)))
    {
        Yukari::Trace("Mesh buffer usage=0x%X unenabled extensions=0x%X",
            Usage, Extra);
        Extra = 0;
    }
    if (pCreateInfo->flags || !Usage || Extra ||
        pCreateInfo->sharingMode != VK_SHARING_MODE_EXCLUSIVE)
    {
        Yukari::Trace("Unsupported buffer bytes=%llu flags=0x%X usage=0x%X "
            "sharing=%u families=%u", pCreateInfo->size, pCreateInfo->flags,
            pCreateInfo->usage, pCreateInfo->sharingMode,
            pCreateInfo->queueFamilyIndexCount);
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    if (!pCreateInfo->size || pCreateInfo->size > Yukari::MaxResourceBytes)
    {
        Yukari::Trace("Buffer rejected bytes=%llu", pCreateInfo->size);
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    auto Buffer = Yukari::Allocate<VkBuffer_T>(pAllocator);
    if (!Buffer)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Buffer->Device = device;
    Buffer->Size = static_cast<uint32_t>(pCreateInfo->size);
    Buffer->Usage = pCreateInfo->usage;
    *pBuffer = Yukari::ToHandle<VkBuffer>(Buffer);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(
    VkDevice device,
    VkBuffer buffer,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(Yukari::FromHandle<VkBuffer_T>(buffer), pAllocator);
}

VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements(
    VkDevice device,
    VkBuffer buffer,
    VkMemoryRequirements* pMemoryRequirements)
{
    UNREFERENCED_PARAMETER(device);
    auto Object = Yukari::FromHandle<VkBuffer_T>(buffer);
    pMemoryRequirements->size = ::BindingBytes(*Object);
    if (pMemoryRequirements->size != Object->Size)
    {
        Yukari::Trace("Buffer requirements bytes=%u binding=%llu",
            Object->Size, pMemoryRequirements->size);
    }
    pMemoryRequirements->alignment = 4;
    pMemoryRequirements->memoryTypeBits = (1u << Yukari::LocalMemory) |
        (1u << Yukari::VisibleMemory);
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory(
    VkDevice device,
    VkBuffer buffer,
    VkDeviceMemory memory,
    VkDeviceSize memoryOffset)
{
    auto Buffer = Yukari::FromHandle<VkBuffer_T>(buffer);
    auto Memory = Yukari::FromHandle<VkDeviceMemory_T>(memory);
    if (!Buffer || Buffer->Device != device || Buffer->Memory ||
        !Memory || Memory->Device != device || Memory->Lazy ||
        Memory->DedicatedImage ||
        (Memory->DedicatedBuffer &&
            (Memory->DedicatedBuffer != buffer || memoryOffset)) ||
        memoryOffset % 4 ||
        memoryOffset >= Memory->Size ||
        ::BindingBytes(*Buffer) > Memory->Size - memoryOffset)
    {
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    Buffer->Memory = Memory;
    Buffer->Offset = static_cast<uint32_t>(memoryOffset);
    if (Memory->DedicatedBuffer)
    {
        Yukari::Trace("Dedicated buffer bound bytes=%u", Buffer->Size);
    }
    Yukari::Trace("Bind offset=%u bytes=%u", Buffer->Offset, Buffer->Size);
    return VK_SUCCESS;
}
