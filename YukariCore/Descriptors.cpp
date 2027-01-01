/*
 * PROJECT:    Yukari
 * FILE:       Descriptors.cpp
 * PURPOSE:    Graphics uniform buffers and combined texture samplers
 *
 * LICENSE:    The MIT License
 */

#include "DrawBatch.h"

struct VkDescriptorPool_T
{
    VkAllocationCallbacks Callbacks = {};
    VkDescriptorSet_T* First = nullptr;
    uint32_t Capacity = 0;
    uint32_t Count = 0;

    VkAllocationCallbacks const* Allocator() const
    {
        return this->Callbacks.pfnAllocation ? &this->Callbacks : nullptr;
    }

    void Reset()
    {
        while (this->First)
        {
            auto Set = this->First;
            this->First = Set->Next;
            Yukari::Free(Set, this->Allocator());
        }
        this->Count = 0;
    }
};

VKAPI_ATTR VkResult VKAPI_CALL vkCreateBufferView(
    VkDevice device,
    VkBufferViewCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkBufferView* pView)
{
    *pView = VK_NULL_HANDLE;
    auto Buffer = Yukari::FromHandle<VkBuffer_T>(pCreateInfo->buffer);
    auto Offset = pCreateInfo->offset;
    auto Format = pCreateInfo->format;
    bool Storage = Buffer && Yukari::StorageTexel(Format) &&
        (Buffer->Usage & VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT) &&
        device->Native.Compute != Yukari::ComputeMode::Unavailable;
    bool Uniform = Buffer && (Buffer->Usage &
        VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
    auto Unit = Yukari::TexelBytes(Format);
    if (!Buffer || Buffer->Device != device || pCreateInfo->flags ||
        (!Storage && !Uniform) || !Unit || Offset % 4 ||
        !Buffer->Contains(Offset, Unit))
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    VkDeviceSize Bytes = pCreateInfo->range == VK_WHOLE_SIZE ?
        (Buffer->Size - Offset) / Unit * Unit : pCreateInfo->range;
    if (!Buffer->Contains(Offset, Bytes) || Bytes % Unit ||
        Bytes > Unit * Yukari::MaxTexels)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    auto View = Yukari::Allocate<VkBufferView_T>(pAllocator);
    if (!View)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    View->Buffer = Buffer;
    View->Offset = static_cast<uint32_t>(Offset);
    View->Bytes = static_cast<uint32_t>(Bytes);
    View->Format = Format;
    View->Storage = Storage;
    VkResult Result = Yukari::CreateTexels(device->Native, *View);
    if (Result != VK_SUCCESS)
    {
        Yukari::Free(View, pAllocator);
        return Result;
    }
    *pView = Yukari::ToHandle<VkBufferView>(View);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyBufferView(
    VkDevice device,
    VkBufferView bufferView,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(Yukari::FromHandle<VkBufferView_T>(bufferView), pAllocator);
}

static VkResult DescribeLayout(
    VkDescriptorSetLayoutCreateInfo const* pCreateInfo,
    VkDescriptorSetLayout_T& Description)
{
    if (pCreateInfo->flags)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    // Sort populated bindings by their Vulkan number. The number of
    // resources is bounded, not the numerical distance between bindings.
    uint32_t Total = 0;
    for (uint32_t Index = 0; Index < pCreateInfo->bindingCount; ++Index)
    {
        auto const& Binding = pCreateInfo->pBindings[Index];
        if (!Binding.descriptorCount)
        {
            continue;
        }
        auto Type = Yukari::BufferType(Binding.descriptorType);
        if (Binding.descriptorCount > Yukari::DescriptorSlots - Total ||
            Description.Index(Binding.binding) != Yukari::DescriptorSlots ||
            (Type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
                Type != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER &&
                Type != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE &&
                Type != VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT &&
                Type != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE &&
                Type != VK_DESCRIPTOR_TYPE_SAMPLER &&
                Type != VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER &&
                Type != VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER &&
                Type != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER))
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        uint32_t At = Description.Count++;
        while (At && Description.Bindings[At - 1].binding > Binding.binding)
        {
            Description.Bindings[At] = Description.Bindings[At - 1];
            --At;
        }
        Description.Bindings[At] = Binding;
        Total += Binding.descriptorCount;
    }
    uint32_t First = 0;
    uint32_t Dynamic = 0;
    for (uint32_t N = 0; N < Description.Count; ++N)
    {
        auto& Binding = Description.Bindings[N];
        Description.FirstSlot[N] = First;
        // Dynamic offsets are dense in binding order, independent of the
        // number of ordinary descriptors preceding them in a large set.
        auto Type = Binding.descriptorType;
        if (Yukari::BufferType(Type) != Type)
        {
            Description.DynamicBase[N] = Dynamic;
            Dynamic += Binding.descriptorCount;
        }
        if (Binding.pImmutableSamplers && (Binding.descriptorType ==
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
            Binding.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER))
        {
            for (uint32_t I = 0; I < Binding.descriptorCount; ++I)
            {
                Description.Immutable[First + I] =
                    Binding.pImmutableSamplers[I];
            }
        }
        Binding.pImmutableSamplers = nullptr;
        First += Binding.descriptorCount;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetDescriptorSetLayoutSupport(
    VkDevice device,
    VkDescriptorSetLayoutCreateInfo const* pCreateInfo,
    VkDescriptorSetLayoutSupport* pSupport)
{
    UNREFERENCED_PARAMETER(device);
    VkDescriptorSetLayout_T Description = {};
    pSupport->supported = ::DescribeLayout(pCreateInfo, Description) ==
        VK_SUCCESS ? VK_TRUE : VK_FALSE;
    Yukari::Trace("Descriptor support bindings=%u supported=%u",
        pCreateInfo->bindingCount, pSupport->supported);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorSetLayout(
    VkDevice device,
    VkDescriptorSetLayoutCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkDescriptorSetLayout* pSetLayout)
{
    UNREFERENCED_PARAMETER(device);
    *pSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout_T Description = {};
    VkResult Result = ::DescribeLayout(pCreateInfo, Description);
    if (Result != VK_SUCCESS)
    {
        Yukari::Trace("Unsupported descriptor set layout bindings=%u",
            pCreateInfo->bindingCount);
        return Result;
    }
    auto Layout = Yukari::Allocate<VkDescriptorSetLayout_T>(pAllocator);
    if (!Layout)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    *Layout = Description;
    if (Layout->Count)
    {
        auto Last = Layout->Count - 1;
        Yukari::Trace("Descriptor layout bindings=%u slots=%u last=%u",
            Layout->Count, Layout->FirstSlot[Last] +
                Layout->Bindings[Last].descriptorCount,
            Layout->Bindings[Last].binding);
    }
    *pSetLayout = Yukari::ToHandle<VkDescriptorSetLayout>(Layout);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorSetLayout(
    VkDevice device,
    VkDescriptorSetLayout descriptorSetLayout,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(Yukari::FromHandle<VkDescriptorSetLayout_T>(
        descriptorSetLayout), pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorPool(
    VkDevice device,
    VkDescriptorPoolCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkDescriptorPool* pDescriptorPool)
{
    UNREFERENCED_PARAMETER(device);
    *pDescriptorPool = VK_NULL_HANDLE;
    if (pCreateInfo->flags & ~VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    auto Pool = Yukari::Allocate<VkDescriptorPool_T>(pAllocator);
    if (!Pool)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Pool->Capacity = pCreateInfo->maxSets;
    if (pAllocator)
    {
        Pool->Callbacks = *pAllocator;
    }
    *pDescriptorPool = Yukari::ToHandle<VkDescriptorPool>(Pool);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorPool(
    VkDevice device,
    VkDescriptorPool descriptorPool,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    auto Pool = Yukari::FromHandle<VkDescriptorPool_T>(descriptorPool);
    if (Pool)
    {
        Pool->Reset();
        Yukari::Free(Pool, pAllocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetDescriptorPool(
    VkDevice device,
    VkDescriptorPool descriptorPool,
    VkDescriptorPoolResetFlags flags)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(flags);
    Yukari::FromHandle<VkDescriptorPool_T>(descriptorPool)->Reset();
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkFreeDescriptorSets(
    VkDevice device,
    VkDescriptorPool descriptorPool,
    uint32_t descriptorSetCount,
    VkDescriptorSet const* pDescriptorSets)
{
    UNREFERENCED_PARAMETER(device);
    auto Pool = Yukari::FromHandle<VkDescriptorPool_T>(descriptorPool);
    for (uint32_t Index = 0; Index < descriptorSetCount; ++Index)
    {
        auto Set = Yukari::FromHandle<VkDescriptorSet_T>(pDescriptorSets[Index]);
        for (auto Link = &Pool->First; *Link; Link = &(*Link)->Next)
        {
            if (*Link == Set)
            {
                *Link = Set->Next;
                --Pool->Count;
                Yukari::Free(Set, Pool->Allocator());
                break;
            }
        }
    }
    return VK_SUCCESS;
}

namespace
{
    template<typename T>
    T* Reserve(uint8_t*& Cursor, uint32_t Count, T const* Initial = nullptr)
    {
        auto Array = ::new (Cursor) T[Count]{};
        Cursor += sizeof(T) * Count;
        if (Initial)
        {
            ::memcpy(Array, Initial, sizeof(T) * Count);
        }
        return Array;
    }

    VkDescriptorSet_T* AllocateSet(VkDescriptorPool_T* Pool,
        VkDescriptorSetLayout_T const& Source)
    {
        // Both counts were bounded by DescribeLayout. Place the 64-bit
        // fields first to preserve alignment on the Win32 ABI as well.
        auto Count = Source.Count;
        auto Slots = Count ? Source.FirstSlot[Count - 1] +
            Source.Bindings[Count - 1].descriptorCount : 0;
        auto Bytes = Slots * (sizeof(VkDescriptorBufferInfo) +
            sizeof(VkDescriptorImageInfo) + sizeof(VkBufferView) +
            sizeof(VkSampler)) + Count * (sizeof(VkDescriptorSetLayoutBinding) +
                2 * sizeof(uint32_t));
        using First = VkDescriptorBufferInfo;
        static_assert(alignof(First) >= alignof(VkDescriptorImageInfo));
        static_assert(alignof(First) >= alignof(VkBufferView));
        static_assert(alignof(First) >= alignof(VkSampler));
        auto Set = Yukari::Allocate<VkDescriptorSet_T, First>(
            Pool->Allocator(), VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, Bytes);
        if (!Set)
        {
            return nullptr;
        }
        auto At = reinterpret_cast<uint8_t*>(Yukari::GetTail<First>(Set));
        Set->Buffers = Reserve<VkDescriptorBufferInfo>(At, Slots);
        Set->Images = Reserve<VkDescriptorImageInfo>(At, Slots);
        Set->Texels = Reserve<VkBufferView>(At, Slots);
        auto& Layout = Set->Layout;
        Layout.Count = Count;
        Layout.Immutable = Reserve(At, Slots, Source.Immutable);
        Layout.Bindings = Reserve(At, Count, Source.Bindings);
        Layout.FirstSlot = Reserve(At, Count, Source.FirstSlot);
        Layout.DynamicBase = Reserve(At, Count, Source.DynamicBase);
        return Set;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateDescriptorSets(
    VkDevice device,
    VkDescriptorSetAllocateInfo const* pAllocateInfo,
    VkDescriptorSet* pDescriptorSets)
{
    auto Handle = pAllocateInfo->descriptorPool;
    auto Pool = Yukari::FromHandle<VkDescriptorPool_T>(Handle);
    uint32_t Count = pAllocateInfo->descriptorSetCount;
    for (uint32_t Index = 0; Index < Count; ++Index)
    {
        bool Full = Pool->Count >= Pool->Capacity;
        auto Source = Yukari::FromHandle<VkDescriptorSetLayout_T>(
            pAllocateInfo->pSetLayouts[Index]);
        auto Set = Full || !Source ? nullptr : ::AllocateSet(Pool, *Source);
        if (!Set)
        {
            ::vkFreeDescriptorSets(device, Handle, Index, pDescriptorSets);
            for (uint32_t N = 0; N < Count; ++N)
            {
                pDescriptorSets[N] = VK_NULL_HANDLE;
            }
            if (!Source)
            {
                Yukari::Trace("Missing descriptor layout at set %u", Index);
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            if (Full)
            {
                Yukari::Trace("Descriptor pool exhausted requested=%u "
                    "capacity=%u rolledBack=%u", Count, Pool->Capacity, Index);
                return VK_ERROR_OUT_OF_POOL_MEMORY;
            }
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        Set->Next = Pool->First;
        Pool->First = Set;
        ++Pool->Count;
        pDescriptorSets[Index] = Yukari::ToHandle<VkDescriptorSet>(Set);
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkUpdateDescriptorSets(
    VkDevice device,
    uint32_t descriptorWriteCount,
    VkWriteDescriptorSet const* pDescriptorWrites,
    uint32_t descriptorCopyCount,
    VkCopyDescriptorSet const* pDescriptorCopies)
{
    UNREFERENCED_PARAMETER(device);
    for (uint32_t Index = 0; Index < descriptorWriteCount; ++Index)
    {
        auto const& Write = pDescriptorWrites[Index];
        auto Set = Yukari::FromHandle<VkDescriptorSet_T>(Write.dstSet);
        uint32_t Binding = Write.dstBinding;
        uint32_t Element = Write.dstArrayElement;
        for (uint32_t N = 0; N < Write.descriptorCount; ++N)
        {
            uint32_t Slot;
            VkDescriptorType Actual;
            if (!Set->Layout.Next(Binding, Element, Slot, &Actual) ||
                Actual != Write.descriptorType)
            {
                return;
            }
            auto Type = Yukari::BufferType(Write.descriptorType);
            if (Type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
                Type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
            {
                Set->Buffers[Slot] = Write.pBufferInfo[N];
            }
            else if (Write.descriptorType ==
                VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER ||
                Write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)
            {
                Set->Texels[Slot] = Write.pTexelBufferView[N];
            }
            else
            {
                Set->Images[Slot] = Write.pImageInfo[N];
            }
        }
    }
    for (uint32_t Index = 0; Index < descriptorCopyCount; ++Index)
    {
        auto const& Copy = pDescriptorCopies[Index];
        auto Source = Yukari::FromHandle<VkDescriptorSet_T>(Copy.srcSet);
        auto Target = Yukari::FromHandle<VkDescriptorSet_T>(Copy.dstSet);
        uint32_t Src = Copy.srcBinding;
        uint32_t Dst = Copy.dstBinding;
        uint32_t A = Copy.srcArrayElement;
        uint32_t B = Copy.dstArrayElement;
        for (uint32_t N = 0; N < Copy.descriptorCount; ++N)
        {
            uint32_t From, To;
            if (!Source->Layout.Next(Src, A, From) ||
                !Target->Layout.Next(Dst, B, To))
            {
                return;
            }
            Target->Images[To] = Source->Images[From];
            if (Source->Layout.Immutable[From])
            {
                Target->Images[To].sampler = Source->Layout.Immutable[From];
            }
            Target->Buffers[To] = Source->Buffers[From];
            Target->Texels[To] = Source->Texels[From];
        }
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSampler(
    VkDevice device,
    VkSamplerCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkSampler* pSampler)
{
    *pSampler = VK_NULL_HANDLE;
    bool Unnormalized = pCreateInfo->unnormalizedCoordinates != VK_FALSE;
    auto Last = device->MirrorClamp && !Unnormalized ?
        VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE :
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    if (pCreateInfo->flags || pCreateInfo->anisotropyEnable ||
        (Unnormalized && (pCreateInfo->magFilter != pCreateInfo->minFilter ||
            pCreateInfo->mipmapMode != VK_SAMPLER_MIPMAP_MODE_NEAREST ||
            pCreateInfo->minLod || pCreateInfo->maxLod ||
            pCreateInfo->compareEnable ||
            pCreateInfo->addressModeU < VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE ||
            pCreateInfo->addressModeV < VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE)) ||
        pCreateInfo->addressModeU > Last || pCreateInfo->addressModeV > Last ||
        pCreateInfo->addressModeW > Last)
    {
        Yukari::Trace("Unsupported sampler flags=%u anisotropy=%u mode=%u",
            pCreateInfo->flags, pCreateInfo->anisotropyEnable,
            pCreateInfo->addressModeU);
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    auto Sampler = Yukari::Allocate<VkSampler_T>(pAllocator);
    if (!Sampler)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult Result = Yukari::CreateSampler(
        device->Native, *pCreateInfo, *Sampler);
    if (Result != VK_SUCCESS)
    {
        Yukari::Free(Sampler, pAllocator);
        return Result;
    }
    // Preserve the coordinate mode; never silently sample it as normalized.
    Sampler->Unnormalized = Unnormalized;
    auto& Point = Sampler->Point;
    // Address modes, border, texel units, per-axis mirror-once and mip
    // interpolation. LOD queries need the original Vulkan mipmap mode.
    Point.Modes = (pCreateInfo->borderColor << 6) | (Unnormalized ? 512u : 0u);
    Point.Modes |= pCreateInfo->mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR ?
        1u << 13 : 0u;
    Point.Modes |= pCreateInfo->minFilter == VK_FILTER_LINEAR ? 1u << 14 : 0u;
    Point.Modes |= pCreateInfo->magFilter == VK_FILTER_LINEAR ? 1u << 15 : 0u;
    if (pCreateInfo->compareEnable)
    {
        Point.Modes |= static_cast<uint32_t>(pCreateInfo->compareOp) << 16;
    }
    VkSamplerAddressMode Modes[] = { pCreateInfo->addressModeU,
        pCreateInfo->addressModeV, pCreateInfo->addressModeW };
    for (uint32_t I = 0; I < 3; ++I)
    {
        if (Modes[I] == VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE)
        {
            Point.Modes |= 1u << (10 + I);
            Modes[I] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        }
        Point.Modes |= Modes[I] << (2 * I);
    }
    Point.Bias = pCreateInfo->mipLodBias;
    Point.Minimum = pCreateInfo->minLod;
    Point.Maximum = pCreateInfo->maxLod;
    *pSampler = Yukari::ToHandle<VkSampler>(Sampler);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySampler(
    VkDevice device,
    VkSampler sampler,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(Yukari::FromHandle<VkSampler_T>(sampler), pAllocator);
}

static bool SameImageClass(VkFormat View, VkFormat Declared)
{
    return Yukari::IntegerStorage(View) == Yukari::IntegerStorage(Declared) &&
        Yukari::SignedStorage(View) == Yukari::SignedStorage(Declared);
}

static VkResult TransferStorageImage(
    VkPipeline_T const& Pipeline,
    VkDescriptorSet_T const* Set,
    Yukari::ResourceSlot const& Slot,
    Yukari::StorageSpan& Span,
    bool Read,
    bool Query = false)
{
    uint32_t Binding = Slot.Binding;
    if (!Set || Set->Layout.Bindings[Binding].descriptorType !=
        VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    auto Index = Set->Layout.FirstSlot[Binding] + Slot.Element;
    auto const& Info = Set->Images[Index];
    auto View = Yukari::FromHandle<VkImageView_T>(Info.imageView);
    if (!View || View->Count != 1)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    // Word addressing uses the declared format, but snapshots and final
    // publication belong to the underlying subresources, not a typed peer.
    auto Image = View->Source();
    auto Format = Slot.Image ? Pipeline.ImageFormats[Slot.Image - 1] :
        Pipeline.PackedColorOutput ? VK_FORMAT_R8G8B8A8_UNORM :
        VK_FORMAT_R32_SFLOAT;
    auto Type = Slot.Image ? Pipeline.ImageTypes[Slot.Image - 1] :
        Pipeline.VolumeOutput ? VK_IMAGE_VIEW_TYPE_3D : Pipeline.RowOutput ?
        VK_IMAGE_VIEW_TYPE_1D : VK_IMAGE_VIEW_TYPE_2D;
    // Incompatible image formats yield poison texels, not device loss.
    // Equal widths keep the same word addresses. Never use the declared
    // stride to access a different-sized physical texel or another mip.
    bool SameWidth = Image->Bytes() == Yukari::TexelBytes(Format);
    if (!Image->Memory || !::SameImageClass(View->Image->Format, Format) ||
        (!SameWidth && (!Read || !Slot.Image)) || Type != View->Type ||
        (Image->Volume && Type != VK_IMAGE_VIEW_TYPE_3D) ||
        !(View->Usage & VK_IMAGE_USAGE_STORAGE_BIT))
    {
        return VK_ERROR_DEVICE_LOST;
    }
    auto Extent = Image->Extent(View->Base);
    uint32_t Plane = Extent.width * Extent.height * Image->Bytes();
    auto Stride = View->Layers > 1 ? Image->Layer(1)->Offset - Image->Offset :
        Plane;
    auto Count = Image->Volume ? Image->Planes(View->Base) : View->Layers;
    // Other mip levels between array layers are not subresources of this
    // view. Use the layer stride for addressing and only transfer this mip.
    Span.Extent[0] = Extent.width;
    Span.Extent[1] = Extent.height;
    Span.Extent[2] = Count;
    Span.Extent[3] = Stride / 4;
    Span.Data = Image->Memory->Host + Image->MipOffset(View->Base);
    Span.Bytes = Stride * (Count - 1) + Plane;
    Yukari::ImageCopy Copy;
    Copy.Memory = Image->Memory;
    Copy.Level = View->Base;
    Copy.Pitch = Extent.width * Image->Bytes();
    Copy.Region.extent = Extent;
    Copy.Read = Read;
    for (uint32_t N = 0; N < Count; ++N)
    {
        Copy.Image = Image->Volume ? Image : Image->Layer(N);
        if (Copy.Image->Layouts[Copy.Level] != Info.imageLayout)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        if (Query || !SameWidth)
        {
            continue;
        }
        Copy.Slice = Image->Volume ? N : 0;
        Copy.Offset = Image->MipOffset(View->Base) + N * Stride;
        auto Status = Yukari::CopyImage(Copy);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
    }
    if (Query)
    {
        return VK_SUCCESS;
    }
    if (!SameWidth)
    {
        Span.Data = nullptr;
        Span.Bytes = 0;
        Yukari::Trace("Storage image width mismatch format=%u declared=%u",
            View->Image->Format, Format);
        return VK_SUCCESS;
    }
    Yukari::Trace("Compute image view type=%u first=%u layers=%u base=%u "
        "planes=%u stride=%u read=%u", View->Type, View->FirstLayer,
        View->Layers, View->Base, Count, Stride, Read ? 1u : 0u);
    return VK_SUCCESS;
}

// Publish each distinct image only once, after all native batches and
// output replays have completed. An input-only image stays untouched.
VkResult Yukari::PublishStorageImages(
    VkPipeline_T const& Pipeline,
    ComputeState const& State)
{
    if (!Pipeline.Storage || Pipeline.TexelOutput)
    {
        return VK_SUCCESS;
    }
    for (uint32_t I = 0; I <= Pipeline.AliasCount; ++I)
    {
        auto const& Slot = I ? Pipeline.Aliases[I - 1] : Pipeline.Output;
        if ((Slot.Image && Pipeline.ImageTypes[Slot.Image - 1] !=
            VK_IMAGE_VIEW_TYPE_MAX_ENUM) || Pipeline.ImageOutput)
        {
            StorageSpan Span;
            auto Status = ::TransferStorageImage(Pipeline, State.Sets[Slot.Set],
                Slot, Span, false);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
        }
    }
    return VK_SUCCESS;
}

static VkResult GetStorageSpan(
    VkDescriptorSet_T const* Set,
    uint32_t Binding,
    uint32_t Element,
    Yukari::StorageSpan& Span,
    uint32_t const* Offsets,
    bool Write = false,
    bool Half = false,
    bool Native = false)
{
    if (!Set || Element >= Set->Layout.Bindings[Binding].descriptorCount ||
        Yukari::BufferType(Set->Layout.Bindings[Binding].descriptorType) !=
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    auto Index = Set->Layout.FirstSlot[Binding] + Element;
    auto Dynamic = Set->Layout.Offset(Binding, Element, Offsets);
    auto const& Info = Set->Buffers[Index];
    auto Buffer = Yukari::FromHandle<VkBuffer_T>(Info.buffer);
    if (!Buffer || !(Buffer->Usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) ||
        Info.offset % 4 || !Buffer->Contains(Info.offset, 1) ||
        (Dynamic && Info.range == VK_WHOLE_SIZE))
    {
        return VK_ERROR_DEVICE_LOST;
    }
    VkDeviceSize Bytes = Info.range == VK_WHOLE_SIZE ?
        Buffer->Size - Info.offset : Info.range;
    if (!Buffer->Contains(Info.offset + Dynamic, Bytes))
    {
        return VK_ERROR_DEVICE_LOST;
    }
    if (Bytes > Yukari::MaxStorageBytes)
    {
        Yukari::Trace(
            "Storage range=%llu exceeds limit=%u write=%u",
            Bytes,
            Yukari::MaxStorageBytes,
            Write ? 1u : 0u);
        return VK_ERROR_DEVICE_LOST;
    }
    auto Begin = Buffer->Offset + static_cast<uint32_t>(Info.offset) + Dynamic;
    // Each typed page ends within the view, not the allocation. FL10_0
    // bounds checks each element. Store limits count complete
    // logical elements, never any padding required by the native UAV.
    Span.Bytes = static_cast<uint32_t>(Bytes) & (Half ? ~1u : ~3u);
    if (!Write)
    {
        Yukari::Trace(
            "Storage input binding=%u offset=%llu whole=%u bytes=%u",
            Set->Layout.Bindings[Binding].binding,
            Info.offset + Dynamic,
            Info.range == VK_WHOLE_SIZE ? 1u : 0u,
            Span.Bytes);
    }
    if (Half)
    {
        Yukari::Trace("Storage range=%llu halfwords=%u write=%u", Bytes,
            Span.Bytes / 2, Write ? 1u : 0u);
    }
    else if (Buffer->Device->Robust)
    {
        Yukari::Trace("Robust storage range=%llu words=%u write=%u", Bytes,
            Span.Bytes / 4, Write ? 1u : 0u);
    }
    auto Memory = Buffer->Memory;
    Span.Data = Memory->Host + Begin;
    Span.Buffer = Info.buffer;
    if (Native && !Memory->HostVisible && Span.Bytes &&
        (!Write || Memory->Size >= Yukari::ResidentInputBytes) &&
        !(Begin % 4) && !(Span.Bytes % 4) &&
        (Write || (Span.Bytes <= Yukari::PartBytes -
            Begin % Yukari::PartBytes &&
            Memory->Parts[Begin / Yukari::PartBytes].Readable)))
    {
        // Keep the logical address for overlap checks. A resident span
        // must not be dereferenced until AccessMirror has succeeded.
        Span.Resident = true;
        return VK_SUCCESS;
    }
    return Memory->AccessMirror(Begin, Write ? Span.Bytes : 0);
}

VkResult Yukari::GetVertexOutput(
    GraphicsState const& State,
    StorageSpan& Output,
    bool Publish)
{
    auto const& Slot = State.Pipeline->Output;
    return ::GetStorageSpan(State.Descriptors[Slot.Set], Slot.Binding,
        Slot.Element, Output, State.Dynamic[Slot.Set], Publish);
}

VkResult Yukari::TransferFragmentOutput(
    GraphicsState const& State,
    StorageSpan& Output,
    bool Publish)
{
    auto const& Writer = *State.Pipeline->FragmentWriter;
    auto const& Slot = Writer.Output;
    auto Set = State.Descriptors[Slot.Set];
    if (!Slot.Image)
    {
        return Publish ? VK_SUCCESS : ::GetStorageSpan(Set, Slot.Binding,
            Slot.Element, Output, State.Dynamic[Slot.Set], true);
    }
    if (!Set || Set->Layout.Bindings[Slot.Binding].descriptorType !=
        VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    auto Index = Set->Layout.FirstSlot[Slot.Binding] + Slot.Element;
    auto View = FromHandle<VkImageView_T>(Set->Images[Index].imageView);
    if (!View || View->Image->Format != Writer.ImageFormats[0] ||
        View->Layers != 1 || View->Image->Samples != VK_SAMPLE_COUNT_1_BIT)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    // The snapshot and publish passes do not implement simultaneous
    // reads and writes through aliased attachment views.
    for (uint32_t N = 0; !Publish && N < State.Pass->InputCount; ++N)
    {
        auto I = State.Pass->Inputs[N].attachment;
        if (I == VK_ATTACHMENT_UNUSED)
        {
            continue;
        }
        if (I >= State.Frame->Count)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        auto const& Target = State.Target(I);
        auto Image = Target.Original ? Target.Original : Target.Image;
        if (Image->Memory == View->Source()->Memory)
        {
            auto Start = Image->MipOffset(Target.Level);
            auto Size = Image->Extent(Target.Level);
            auto Other = View->Source()->MipOffset(View->Base);
            auto Extent = View->Source()->Extent(View->Base);
            if (Start < Other + uint64_t(Extent.width) * Extent.height *
                View->Source()->Bytes() && Other < Start +
                uint64_t(Size.width) * Size.height * Image->Bytes() *
                    Image->Planes(Target.Level) * Image->Samples)
            {
                return VK_ERROR_DEVICE_LOST;
            }
        }
    }
    return ::TransferStorageImage(Writer, Set, Slot, Output, !Publish);
}

static VkResult GetUniform(
    VkDescriptorSet_T const* Set,
    Yukari::ResourceSlot const& Source,
    Yukari::StorageSpan& Data,
    uint32_t const* Offsets)
{
    auto Binding = Source.Binding;
    if (!Set ||
        Source.Element >= Set->Layout.Bindings[Binding].descriptorCount ||
        Yukari::BufferType(Set->Layout.Bindings[Binding].descriptorType) !=
            VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    auto Slot = Set->Layout.FirstSlot[Binding] + Source.Element;
    auto Dynamic = Set->Layout.Offset(Binding, Source.Element, Offsets);
    auto const& Info = Set->Buffers[Slot];
    auto Buffer = Yukari::FromHandle<VkBuffer_T>(Info.buffer);
    if (!Buffer || !(Buffer->Usage & VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) ||
        !Buffer->Contains(Info.offset, 1) ||
        (Dynamic && Info.range == VK_WHOLE_SIZE))
    {
        return VK_ERROR_DEVICE_LOST;
    }
    VkDeviceSize Bytes = Info.range == VK_WHOLE_SIZE ?
        Buffer->Size - Info.offset : Info.range;
    if (Bytes > 65536 || !Buffer->Contains(Info.offset + Dynamic, Bytes) ||
        Buffer->Memory->AccessMirror() != VK_SUCCESS)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    Data.Data = Buffer->Memory->Host + Buffer->Offset + Info.offset + Dynamic;
    Data.Bytes = static_cast<uint32_t>(Bytes);
    if (Buffer->Device->Robust)
    {
        // The native CB is zero-padded to 16 bytes. Do not synthesize a
        // partial scalar from a prefix and unrelated bytes or padding.
        Data.Bytes &= ~3u;
        Yukari::Trace("Robust uniform range=%llu words=%u", Bytes,
            Data.Bytes / 4);
        if (!Data.Bytes)
        {
            static uint8_t Zero[4] = {};
            Data.Data = Zero;
            Data.Bytes = sizeof(Zero);
        }
    }
    return VK_SUCCESS;
}

static VkResult GetStorageTexels(VkDescriptorSet_T const* Set,
    Yukari::ResourceSlot const& Slot, VkFormat Format,
    Yukari::StorageSpan& Span, bool Write, bool Query = false)
{
    if (!Set || Set->Layout.Bindings[Slot.Binding].descriptorType !=
        VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    auto Index = Set->Layout.FirstSlot[Slot.Binding] + Slot.Element;
    auto View = Yukari::FromHandle<VkBufferView_T>(Set->Texels[Index]);
    if (!View || !View->Storage || Yukari::Components(View->Format) != Format)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    auto Buffer = View->Buffer;
    auto Begin = Buffer->Offset + View->Offset;
    if (!Query && Buffer->Memory->AccessMirror(Begin,
        Write ? View->Bytes : 0) != VK_SUCCESS)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    Span.Data = Buffer->Memory->Host + Begin;
    Span.Bytes = View->Bytes;
    Span.Extent[0] = View->Bytes / Yukari::TexelBytes(Format);
    Span.Extent[1] = 1;
    Span.Extent[2] = 1;
    if (Query)
    {
        return VK_SUCCESS;
    }
    Yukari::Trace("Compute storage texel format=%u offset=%u bytes=%u write=%u",
        Format, View->Offset, Span.Bytes, Write ? 1u : 0u);
    return VK_SUCCESS;
}

static bool ValidSample(
    VkImageView_T const& View,
    VkImageLayout Layout,
    VkImageUsageFlagBits Usage = VK_IMAGE_USAGE_SAMPLED_BIT)
{
    if (!(View.Usage & Usage) ||
        (View.Image->Volume && View.Type != VK_IMAGE_VIEW_TYPE_3D))
    {
        return false;
    }
    for (uint32_t K = 0; K < View.Layers; ++K)
    {
        auto Layer = View.Source()->Layer(K);
        for (uint32_t I = 0; I < View.Count; ++I)
        {
            if (!Layer->Matches(View.Base + I, Layout, View.Aspects))
            {
                return false;
            }
        }
    }
    return true;
}

// FL10_0 cannot create an array SRV on a texture with the native cube
// flag. Materialize just the requested faces as an ordinary array when
// the stage needs individual depth taps. The SRV retains the snapshot.
static VkResult SampleBinding(
    VkImageView_T const& View,
    Yukari::StageMap const& Pipeline,
    uint32_t Slot,
    Yukari::ComPtr<IUnknown>& Binding)
{
    auto Bit = uint64_t(1) << Slot;
    bool Planes = (Pipeline.SamplePlanes & Bit) != 0;
    if (!Planes && !(Pipeline.FaceViews & Bit))
    {
        Binding = View.Sample;
        return Yukari::PrepareSample(View);
    }
    if (Planes ? (View.Image->Samples != VK_SAMPLE_COUNT_4_BIT ||
        (View.Type != VK_IMAGE_VIEW_TYPE_2D &&
            View.Type != VK_IMAGE_VIEW_TYPE_2D_ARRAY)) :
        (View.Type != VK_IMAGE_VIEW_TYPE_CUBE &&
            View.Type != VK_IMAGE_VIEW_TYPE_CUBE_ARRAY))
    {
        return VK_ERROR_DEVICE_LOST;
    }
    auto Array = View;
    Array.SamplePlanes = Planes;
    Array.Type = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    Array.Array.Reset();
    Array.Sample.Reset();
    auto Result = Yukari::CreateSampleView(Array);
    if (Result != VK_SUCCESS)
    {
        return Result;
    }
    Binding = Array.Sample;
    Yukari::Trace("%s slot=%u layers=%u levels=%u",
        Planes ? "Sample planes" : "Depth faces", Slot, Array.Layers,
        Array.Count);
    return Yukari::PrepareSample(Array);
}

// Integer point sampling uses typed loads. Keep sampler state indexed by
// the shader's mapped s-register, including immutable and separate samplers.
struct SamplingTable
{
    VkSampler_T::Parameters States[Yukari::SamplerSlots];
    uint32_t Views[Yukari::FirstRead][4] = {};
    uint32_t Raster[4] = {};
    float Viewport[4] = {};

    void Bind(uint32_t Slot, VkImageView_T const& View)
    {
        auto Size = View.Image->Extent(View.Base);
        // Bits 0..11 select channels. Preserve the actual sample count
        // for size queries in stages without native MS texture access.
        this->Views[Slot][0] = View.Channels |
            (View.Image->Format == VK_FORMAT_D16_UNORM ? 4096u : 0u) |
            (View.Image->Samples << 16);
        this->Views[Slot][1] = Size.width;
        this->Views[Slot][2] = Size.height;
        // Manual integer border returns and expanded packed RGB backing
        // must still provide the missing Vulkan components before swizzle.
        uint32_t Components = 4;
        switch (View.Image->Format)
        {
        case VK_FORMAT_R8_SINT:
        case VK_FORMAT_R8_UINT:
        case VK_FORMAT_R16_SINT:
        case VK_FORMAT_R16_UINT:
        case VK_FORMAT_R32_SINT:
        case VK_FORMAT_R32_UINT:
            Components = 1;
            break;
        case VK_FORMAT_R8G8_SINT:
        case VK_FORMAT_R8G8_UINT:
        case VK_FORMAT_R16G16_SINT:
        case VK_FORMAT_R16G16_UINT:
        case VK_FORMAT_R32G32_SINT:
        case VK_FORMAT_R32G32_UINT:
            Components = 2;
            break;
        case VK_FORMAT_R5G6B5_UNORM_PACK16:
        case VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
        case VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK:
            Components = 3;
            break;
        default:
            break;
        }
        static_assert(Yukari::MaxVolume < 4096);
        bool Cube = View.Type == VK_IMAGE_VIEW_TYPE_CUBE ||
            View.Type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        static_assert(Yukari::MaxLayers < 4096);
        auto Depth = View.Image->Volume ? View.Image->Planes(View.Base) :
            View.Layers;
        this->Views[Slot][3] = Components | (Cube ? 8u : 0u) |
            (Depth << 4) | (View.Count << 16);
        if (View.Channels)
        {
            Yukari::Trace("View mapping slot=%u channels=0x%X size=%ux%u",
                Slot, View.Channels, Size.width, Size.height);
        }
    }
};

static VkResult UploadPointStates(
    Yukari::NativeDevice const& Native,
    uint32_t Mask,
    SamplingTable const& States,
    Yukari::ComPtr<IUnknown>& Target,
    Yukari::DrawCache* Cache = nullptr)
{
    static_assert(sizeof(VkSampler_T::Parameters) == 16);
    static_assert(offsetof(SamplingTable, Views) == 16 * Yukari::SamplerSlots);
    static_assert(offsetof(SamplingTable, Raster) == 16 * 64);
    static_assert(offsetof(SamplingTable, Viewport) == 16 * 65);
    auto View = Cache ? Cache->Sampling.Find(&States, sizeof(States)) : nullptr;
    if (View)
    {
        Target = View;
    }
    else
    {
        VkBufferView_T Table;
        Table.Format = VK_FORMAT_R32G32B32A32_UINT;
        Table.Bytes = sizeof(States);
        auto Result = Yukari::CreateTexels(Native, Table);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        Yukari::Upload(Native, Table.Native, 0, Table.Bytes, &States);
        Target = Table.View;
        if (Cache)
        {
            Cache->Sampling.Store(&States, Table.Bytes, Target);
        }
    }
    Yukari::Trace("SM4 point states t%u mask=0x%X", Yukari::PointSlot, Mask);
    return VK_SUCCESS;
}

// Repack the immutable upload for a BGRA buffer view without changing
// the Vulkan allocation. The typed SRV performs normalization on the GPU.
static void UploadTexels(Yukari::NativeDevice const& Native,
    VkBufferView_T const& View)
{
    auto Buffer = View.Buffer;
    auto Data = Buffer->Memory->Host + Buffer->Offset + View.Offset;
    if (!Yukari::BgraOrder(View.Format))
    {
        Yukari::Upload(Native, View.Native, 0, View.Bytes, Data);
        return;
    }
    uint8_t Bytes[4096];
    for (uint32_t I = 0; I < View.Bytes;)
    {
        uint32_t Count = View.Bytes - I;
        if (Count > sizeof(Bytes))
        {
            Count = sizeof(Bytes);
        }
        for (uint32_t J = 0; J < Count; J += 4)
        {
            Bytes[J] = Data[I + J + 2];
            Bytes[J + 1] = Data[I + J + 1];
            Bytes[J + 2] = Data[I + J];
            Bytes[J + 3] = Data[I + J + 3];
        }
        Yukari::Upload(Native, View.Native, I, Count, Bytes);
        I += Count;
    }
    Yukari::Trace("BGRA texel upload bytes=%u", View.Bytes);
}

VkResult Yukari::GetComputeBindings(
    NativeDevice const& Native,
    VkPipeline_T const& Pipeline,
    ComputeState const& State,
    ComputeBindings& Bindings)
{
    SamplingTable Table;
    for (uint32_t N = 0; N < Pipeline.SampleCount; ++N)
    {
        auto const& Source = Pipeline.Samples[N];
        auto Set = State.Sets[Source.Set];
        if (!Set)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        auto Index = Set->Layout.FirstSlot[Source.Binding] + Source.Element;
        if (Pipeline.Dimensions[N] == VK_IMAGE_VIEW_TYPE_MAX_ENUM)
        {
            auto View = FromHandle<VkBufferView_T>(Set->Texels[Index]);
            if (!View || !View->View ||
                View->Buffer->Memory->AccessMirror() != VK_SUCCESS)
            {
                return VK_ERROR_DEVICE_LOST;
            }
            ::UploadTexels(Native, *View);
            Table.Views[N][1] = View->Bytes / TexelBytes(View->Format);
            Bindings.Textures[N] = View->View;
            Trace("Compute uniform texel t%u format=%u offset=%u bytes=%u",
                FirstTexture + N, View->Format, View->Offset, View->Bytes);
            continue;
        }
        auto const& Info = Set->Images[Index];
        auto View = FromHandle<VkImageView_T>(Info.imageView);
        if (!View || !View->Sample || View->Type != Pipeline.Dimensions[N])
        {
            return VK_ERROR_DEVICE_LOST;
        }
        if (!::ValidSample(*View, Info.imageLayout))
        {
            return VK_ERROR_DEVICE_LOST;
        }
        auto Status = ::SampleBinding(*View, Pipeline, N, Bindings.Textures[N]);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        Table.Bind(N, *View);
        Trace("Compute sample t%u format=%u base=%u levels=%u element=%u "
            "type=%u first=%u layers=%u", FirstTexture + N,
            View->Image->Format, View->Base, View->Count, Source.Element,
            View->Type, View->FirstLayer, View->Layers);
    }
    for (uint32_t N = 0; N < Pipeline.SamplerCount; ++N)
    {
        auto const& Source = Pipeline.Samplers[N];
        auto Set = State.Sets[Source.Set];
        if (!Set)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        auto Index = Set->Layout.FirstSlot[Source.Binding] + Source.Element;
        auto Fixed = Set->Layout.Immutable[Index];
        auto Sampler = FromHandle<VkSampler_T>(Fixed ? Fixed :
            Set->Images[Index].sampler);
        bool Coordinates = (Pipeline.PointMask | Pipeline.CoordinateMask) &
            (1u << N);
        if (!Sampler || (Sampler->Unnormalized && !Coordinates))
        {
            return VK_ERROR_DEVICE_LOST;
        }
        Bindings.Samplers[N] = Sampler->State;
        Table.States[N] = Sampler->Point;
        Trace("Compute sampler s%u immutable=%u element=%u", N,
            Fixed ? 1u : 0u, Source.Element);
    }
    if (Pipeline.PointMask || Pipeline.ViewTable)
    {
        auto Result = ::UploadPointStates(Native, Pipeline.PointMask,
            Table, Bindings.PointStates);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    for (uint32_t N = 0; N < Pipeline.UniformCount; ++N)
    {
        auto const& Source = Pipeline.Uniforms[N];
        auto Set = State.Sets[Source.Set];
        StorageSpan Data;
        VkResult Result = ::GetUniform(Set, Source, Data,
            State.Dynamic[Source.Set]);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        auto Slot = Set->Layout.FirstSlot[Source.Binding] + Source.Element;
        auto Buffer = FromHandle<VkBuffer_T>(Set->Buffers[Slot].buffer);
        Result = CreateConstants(Buffer->Device->Native, Bindings.Uniforms[N],
            Data.Data, Data.Bytes);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        Trace("Compute uniform slot=%u bytes=%u", FirstUniform + N, Data.Bytes);
    }
    if (Pipeline.ComputePush)
    {
        Bindings.Push = State.Push;
    }
    if (Pipeline.BufferInfo)
    {
        Bindings.Info.Scalars = Pipeline.Scalars;
    }
    StorageSpan Images[StorageImages] = {};
    // A size query does not read any texels. Resolve its metadata even
    // when it is the only use, without copying uninitialized image data.
    for (uint32_t N = 0; N < Pipeline.WordImages; ++N)
    {
        auto const& Slot = Pipeline.Queries[N];
        if (!Slot.Image)
        {
            continue;
        }
        StorageSpan View;
        auto Set = State.Sets[Slot.Set];
        auto Type = Pipeline.ImageTypes[N];
        auto Format = Pipeline.ImageFormats[N];
        auto Result = Type == VK_IMAGE_VIEW_TYPE_MAX_ENUM ?
            ::GetStorageTexels(Set, Slot, Format, View, false, true) :
            ::TransferStorageImage(Pipeline, Set, Slot, View, true, true);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        auto Size = Bindings.Info.Images[Slot.Image - 1];
        ::memcpy(Size, View.Extent, sizeof(View.Extent));
        Trace("Compute dimensions type=%u format=%u extent=%u,%u,%u",
            Type, Format, Size[0], Size[1], Size[2]);
    }
    // Only independent SSBO dispatches can borrow the native allocation.
    // Replay, journals and image writers consume private host snapshots.
    bool Resident = Pipeline.Storage && !Pipeline.NativeGroups &&
        !Pipeline.ImageOutput && !Pipeline.WordImages &&
        !Pipeline.Ordered && !Pipeline.GroupPhases &&
        !Pipeline.JournalBytes && !Pipeline.CheckpointWords &&
        !Pipeline.Paired && !Pipeline.ProducerMask;
    uint32_t Partial = 0;
    auto Resolve = [&](
        ResourceSlot const& Slot,
        StorageSpan& Data,
        bool Write)
    {
        if (Slot.Image)
        {
            auto& Image = Images[Slot.Image - 1];
            auto Format = Pipeline.ImageFormats[Slot.Image - 1];
            bool Texel = Pipeline.ImageTypes[Slot.Image - 1] ==
                VK_IMAGE_VIEW_TYPE_MAX_ENUM;
            if (!Image.Data || (Texel && Write))
            {
                auto Result = Texel ? ::GetStorageTexels(State.Sets[Slot.Set],
                    Slot, Format, Image, Write) : ::TransferStorageImage(
                    Pipeline, State.Sets[Slot.Set], Slot, Image, true);
                if (Result != VK_SUCCESS)
                {
                    return Result;
                }
                auto Size = Bindings.Info.Images[Slot.Image - 1];
                ::memcpy(Size, Image.Extent, sizeof(Image.Extent));
                if (!Image.Bytes)
                {
                    // Keep the real query dimensions, but bind only a private
                    // zero word for poison reads. A writer needs a full texel.
                    if (Write || Texel || Partial >= 2 * StorageSlots)
                    {
                        return VK_ERROR_DEVICE_LOST;
                    }
                    Data.Data = reinterpret_cast<uint8_t*>(
                        &Bindings.Partial[Partial++]);
                    Data.Bytes = 4;
                    return VK_SUCCESS;
                }
                if (!Texel)
                {
                    bool Integer = IntegerStorage(Format);
                    Trace("Compute %s image extent=%u,%u bytes=%u slot=%u",
                        Integer ? "integer" : "color", Size[0], Size[1],
                        Image.Bytes, Slot.Image);
                }
            }
            Data = Image;
            return VK_SUCCESS;
        }
        auto Result = ::GetStorageSpan(
            State.Sets[Slot.Set],
            Slot.Binding,
            Slot.Element,
            Data,
            State.Dynamic[Slot.Set],
            Write,
            Slot.Half,
            !Write || Resident);
        if (Result == VK_SUCCESS && !Data.Bytes)
        {
            // A native buffer cannot have zero length. A private zero
            // source or discard target cannot expose any allocation bytes.
            if (Partial >= 2 * StorageSlots)
            {
                return VK_ERROR_DEVICE_LOST;
            }
            auto Word = &Bindings.Partial[Partial++];
            Data.Data = reinterpret_cast<uint8_t*>(Word);
            if (Write)
            {
                Data.Bytes = 4;
                Data.Discard = true;
            }
        }
        return Result;
    };
    bool Paged = false;
    for (uint32_t N = 0; N < Pipeline.InputCount; ++N)
    {
        auto const& Source = Pipeline.Inputs[N];
        auto Result = Resolve(Source, Bindings.Inputs[N], false);
        if (Result != VK_SUCCESS)
        {
            Trace("Invalid storage input set=%u binding=%u", Source.Set,
                Source.Binding);
            return Result;
        }
        Bindings.Info.Bytes[N] = Bindings.Inputs[N].Bytes;
        Paged |= !Source.Image && Bindings.Info.Bytes[N] > PartBytes;
        if (!Bindings.Inputs[N].Bytes)
        {
            Bindings.Inputs[N].Bytes = 4;
        }
    }
    if (!Pipeline.Storage)
    {
        return VK_SUCCESS;
    }
    auto Set = State.Sets[Pipeline.Output.Set];
    auto& Span = Bindings.Output;
    uint32_t Binding = Pipeline.Output.Binding;
    if (Pipeline.TexelOutput)
    {
        return ::GetStorageTexels(Set, Pipeline.Output, VK_FORMAT_R32_SFLOAT,
            Span, true);
    }
    if (Pipeline.ImageOutput)
    {
        return ::TransferStorageImage(Pipeline, Set, Pipeline.Output, Span,
            true);
    }
    if (Resolve(Pipeline.Output, Span, true) != VK_SUCCESS)
    {
        Trace("Invalid storage output binding=%u", Binding);
        return VK_ERROR_DEVICE_LOST;
    }
    uint32_t Journal = 0;
    auto Overlap = [](StorageSpan const& Left, StorageSpan const& Right)
    {
        auto A = reinterpret_cast<uintptr_t>(Left.Data);
        auto B = reinterpret_cast<uintptr_t>(Right.Data);
        return A < B ? B - A < Left.Bytes : A - B < Right.Bytes;
    };
    if (Pipeline.NativeGroups)
    {
        // One UAV per disjoint writable range, initialized with its original
        // bytes. Overlapping views require the single-target GPU program.
        for (uint32_t N = 0; N < Pipeline.AliasCount; ++N)
        {
            auto& Other = Bindings.Additional[N];
            auto Result = Resolve(Pipeline.Aliases[N], Other, true);
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
            for (uint32_t I = 0; I <= N; ++I)
            {
                if (Overlap(Other, I ? Bindings.Additional[I - 1] : Span))
                {
                    return Pipeline.Replay ? VK_NOT_READY :
                        VK_ERROR_DEVICE_LOST;
                }
            }
        }
        for (uint32_t N = 0; N <= Pipeline.AliasCount; ++N)
        {
            auto const& View = N ? Bindings.Additional[N - 1] : Span;
            for (uint32_t I = 0; I < Pipeline.InputCount; ++I)
            {
                if (Overlap(View, Bindings.Inputs[I]))
                {
                    return Pipeline.Replay ? VK_NOT_READY :
                        VK_ERROR_DEVICE_LOST;
                }
            }
            auto const& Slot = N ? Pipeline.Aliases[N - 1] : Pipeline.Output;
            Trace("Compute UAV u%u set=%u binding=%u bytes=%u", N, Slot.Set,
                Slot.Binding, View.Discard ? 0 : View.Bytes);
        }
    }
    // Coalesce identical views into the same pass. Validate every range
    // before starting any write; partial aliases cannot be replayed safely.
    auto First = Pipeline.Output;
    Bindings.Masks[0] = Pipeline.MaskedStores ? 1u : 0u;
    auto Aliases = Pipeline.NativeGroups ? 0u : Pipeline.AliasCount;
    for (uint32_t N = 0; N < Aliases; ++N)
    {
        auto const& Alias = Pipeline.Aliases[N];
        auto const& Guard = Pipeline.Guards[N + 1];
        if (Guard.Values && Bindings.Push && Pipeline.MaskedStores &&
            !Pipeline.ProducerMask && !Pipeline.OrderedBatch)
        {
            uint32_t Value = 0;
            ::memcpy(&Value, Bindings.Push + Guard.Offset, sizeof(Value));
            if (Value >= 32 || !(Guard.Values & (1u << Value)))
            {
                // Input SRVs remain bound. No invocation of this dispatch
                // can store through this view, even if it aliases a reader.
                Trace("Compute inactive mask=%u push=%u value=%u",
                    2u << N, Guard.Offset, Value);
                continue;
            }
        }
        StorageSpan Other;
        if (Resolve(Alias, Other, Pipeline.MaskedStores) != VK_SUCCESS)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        uint32_t Pass = 0;
        for (; Pass < Bindings.Passes; ++Pass)
        {
            auto const& View = Pass ? Bindings.Additional[Pass - 1] : Span;
            // Merge only exact views. Check every input against the
            // combined mask below, even when only one pass remains.
            if (Other.Data == View.Data && Other.Bytes == View.Bytes &&
                Other.Buffer == View.Buffer &&
                (!Pipeline.Ordered || (Pipeline.MaskedStores &&
                    !Pipeline.OrderedBatch)) && !Pipeline.WordImages)
            {
                break;
            }
            if (!Pipeline.MaskedStores || Overlap(Other, View))
            {
                Trace("Nonidentical writable storage aliases rejected");
                return VK_ERROR_DEVICE_LOST;
            }
        }
        if (Pipeline.MaskedStores)
        {
            if (Pass == Bindings.Passes)
            {
                Bindings.Additional[Pass - 1] = Other;
                ++Bindings.Passes;
            }
            Bindings.Masks[Pass] |= 2u << N;
            if (Pipeline.ProducerMask == (2u << N))
            {
                First = Alias;
            }
        }
    }
    if (Pipeline.ProducerMask)
    {
        uint32_t Pass = 0;
        while (Pass < Bindings.Passes &&
            Bindings.Masks[Pass] != Pipeline.ProducerMask)
        {
            ++Pass;
        }
        if (Bindings.Passes < 2 || Pass == Bindings.Passes)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        if (Pass)
        {
            std::swap(Bindings.Masks[0], Bindings.Masks[Pass]);
            std::swap(Span, Bindings.Additional[Pass - 1]);
        }
    }
    // Decide only after coalescing identical writers. A partial write to
    // one suballocation should not download every newer byte of the heap.
    // Distinct outputs still require the complete rollback path.
    for (uint32_t N = 0; N < Bindings.Passes; ++N)
    {
        auto& View = N ? Bindings.Additional[N - 1] : Span;
        if (!View.Resident)
        {
            continue;
        }
        auto Memory = FromHandle<VkBuffer_T>(View.Buffer)->Memory;
        auto Offset = static_cast<uint32_t>(View.Data - Memory->Host);
        auto Bytes = Pipeline.LinearBytes(Bindings, View.Bytes);
        if (Bytes && View.Bytes >= ResidentInputBytes)
        {
            View.Resident = !(Bytes % 16) && !(Pipeline.LocalSizeX % 4);
        }
        else
        {
            bool Shared = View.Bytes < Memory->Size &&
                Memory->Latest == VkDeviceMemory_T::Owner::Native;
            View.Resident = Bindings.Passes == 1 &&
                (Bindings.Chain || Shared) && !(View.Bytes % 16) &&
                View.Bytes <= PartBytes / Pipeline.Lanes &&
                View.Bytes <= PartBytes - Offset % PartBytes &&
                Memory->Parts[Offset / PartBytes].Readable;
        }
        if (!View.Resident)
        {
            auto Status = Memory->AccessMirror(Offset, View.Bytes);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
        }
    }
    // Count the union of feedback ranges, not the largest individual
    // view. A small union cannot exhaust the journal's word keys.
    Bindings.CheckJournal = Pipeline.SparseJournal && Pipeline.WordImages;
    if (Paged ||
        Span.Bytes > PartBytes ||
        Pipeline.IndependentTile ||
        Pipeline.MaskedStores ||
        Pipeline.Ordered ||
        Pipeline.WordImages)
    {
        for (uint32_t N = 0; N < Bindings.Passes; ++N)
        {
            auto const& View = N ? Bindings.Additional[N - 1] : Span;
            for (uint32_t I = 0; I < Pipeline.InputCount; ++I)
            {
                if (!Overlap(View, Bindings.Inputs[I]))
                {
                    continue;
                }
                // Both 16- and 32-bit views use the original byte range.
                // Coalescing identical output views can shift subsequent
                // pass numbers. Check the actual writer mask, not N - 1.
                auto const& Reader = Pipeline.Inputs[I];
                bool Same = false;
                for (uint32_t K = 0; K <= Pipeline.AliasCount; ++K)
                {
                    auto const& Writer = K ? Pipeline.Aliases[K - 1] :
                        Pipeline.Output;
                    if (Writer.Set == Reader.Set &&
                        Writer.Binding == Reader.Binding &&
                        Writer.Element == Reader.Element)
                    {
                        Same = Pipeline.MaskedStores ?
                            Bindings.Masks[N] == (1u << K) : !K;
                        break;
                    }
                }
                if (Same && Pipeline.JournalBytes && !Bindings.CheckJournal)
                {
                    // Each R16 element occupies a whole value in the journal.
                    auto Bytes = Reader.Half ? View.Bytes * 2 : View.Bytes;
                    if (Bytes <= Pipeline.JournalBytes - Journal)
                    {
                        Journal += Bytes;
                    }
                    else if (Pipeline.SparseJournal)
                    {
                        Bindings.CheckJournal = true;
                    }
                    else
                    {
                        Trace("Storage journal span rejected bytes=%u",
                            View.Bytes);
                        return VK_ERROR_DEVICE_LOST;
                    }
                }
                if (!Same)
                {
                    auto const& Input = Bindings.Inputs[I];
                    // A single unmasked target is always writer zero.
                    auto Mask = Pipeline.MaskedStores ? Bindings.Masks[N] :
                        Pipeline.AliasCount ? 0u : 1u;
                    if (!Mask || !View.Buffer || View.Buffer != Input.Buffer ||
                        View.Data != Input.Data || View.Bytes != Input.Bytes ||
                        (Pipeline.SnapshotWriters[I] & Mask) != Mask)
                    {
                        Trace("Overlapping storage input rejected");
                        return VK_ERROR_DEVICE_LOST;
                    }
                    Trace("Compute snapshot mask=%u input=%u bytes=%u",
                        Mask, I, View.Bytes);
                }
                if (!N && Pipeline.ProducerMask)
                {
                    Trace(
                        "Compute producer mask=%u input=%u bytes=%u",
                        Pipeline.ProducerMask,
                        I,
                        View.Bytes);
                }
            }
        }
    }
    for (uint32_t N = 0; N < Bindings.Passes; ++N)
    {
        auto const& View = N ? Bindings.Additional[N - 1] : Span;
        auto Bytes = View.Bytes;
        if (Bindings.CheckJournal)
        {
            // The private overflow word may occupy its own output window.
            if (Pipeline.Paired ||
                Pipeline.ProducerMask ||
                (Pipeline.Lanes != 1 && !Pipeline.HalfFeedback) ||
                (Pipeline.WordImages && !Pipeline.Output.Image) ||
                Bytes % (4 / Pipeline.Lanes) ||
                Bytes > MaxStorageBytes)
            {
                return VK_ERROR_DEVICE_LOST;
            }
            Trace("Compute %s journal bytes=%u slots=%u",
                Pipeline.Output.Image ? "image" : "buffer",
                Bytes,
                Pipeline.JournalBytes / 4);
            Bytes += sizeof(uint32_t);
        }
        else if (Pipeline.Paired ||
            (N + 1 == Bindings.Passes && !Pipeline.OrderedBatch))
        {
            // Paired execution reserves all snapshots with conflict flags.
            // Only the last output of a single batch may publish directly.
            // Later passes or batches can still fail allocating a window.
            continue;
        }
        Bindings.Snapshot[N].reset(new (std::nothrow) uint8_t[Bytes]);
        if (!Bindings.Snapshot[N])
        {
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    }
    if (Pipeline.JournalBytes && !Bindings.CheckJournal)
    {
        Trace("Compute journal bytes=%u limit=%u", Journal,
            Pipeline.JournalBytes);
    }
    if (Pipeline.InputCount || Pipeline.ComputePush)
    {
        Trace("Compute inputs=%u push=%u aliases=%u lanes=%u scatter=%u",
            Pipeline.InputCount, Pipeline.ComputePush ? 1u : 0u,
            Pipeline.AliasCount, Pipeline.Lanes,
            Pipeline.Geometry ? 1u : 0u);
    }
    Trace("Compute output set=%u binding=%u bytes=%u", First.Set,
        State.Sets[First.Set]->Layout.Bindings[First.Binding].binding,
        Span.Bytes);
    return VK_SUCCESS;
}

VkResult Yukari::BindResources(
    NativeDevice const& Native,
    Draw const& Command,
    DrawConstants& Constants)
{
    auto const& State = Command.State;
    auto Pipeline = State.Pipeline;
    for (uint32_t N = 0; N < Pipeline->LoadCount; ++N)
    {
        auto const& Source = Pipeline->Loads[N];
        auto Set = State.Descriptors[Source.Set];
        if (!Set || Source.Image >= State.Pass->InputCount)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        auto Ref = State.Pass->Inputs[Source.Image];
        if (Ref.attachment >= State.Frame->Count)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        auto Slot = Set->Layout.FirstSlot[Source.Binding] + Source.Element;
        auto const& Info = Set->Images[Slot];
        auto View = FromHandle<VkImageView_T>(Info.imageView);
        auto const& Target = State.Target(Ref.attachment);
        auto Image = Target.Original ? Target.Original : Target.Image;
        auto Layer = Image->Volume ? 0u : State.ViewIndex;
        if (!View || State.ViewIndex >= View->Layers ||
            View->Source()->Layer(Layer) != Image ||
            View->Base != Target.Level ||
            (!Image->Depth() && View->Image->Format != Target.Image->Format) ||
            !(View->Usage & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) ||
            (Image->Volume && View->FirstLayer + State.ViewIndex !=
                Target.Slice))
        {
            return VK_ERROR_DEVICE_LOST;
        }
        // The descriptor selects one aspect. Both render pass APIs may
        // further restrict which aspects are available to this input.
        auto Aspects = State.Pass->InputAspects[Source.Image];
        VkImageAspectFlags Aspect = !Image->Depth() ?
            VK_IMAGE_ASPECT_COLOR_BIT :
            View->Image->Format == VK_FORMAT_R32_UINT ?
            VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
        bool Stencil = Aspect == VK_IMAGE_ASPECT_STENCIL_BIT;
        auto Layout = Stencil ? State.Pass->StencilLayouts[
            State.Pass->FirstInput + Source.Image] : Ref.layout;
        if ((Aspects && !(Aspects & Aspect)) ||
            VkImage_T::AspectLayout(Info.imageLayout, Stencil) !=
                VkImage_T::AspectLayout(Layout, Stencil) ||
            !Image->Matches(Target.Level, Layout, Aspect))
        {
            return VK_ERROR_DEVICE_LOST;
        }
        // Select the same relative layer as the output and depth targets.
        if (Image->Depth() && View->Original &&
            RefreshView(*View) != VK_SUCCESS)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        VkImageView_T Read;
        Read.Image = Image->Depth() ? View->Image->Layer(Layer) : Target.Image;
        Read.Base = Target.Level;
        Read.Layers = 1;
        Read.Count = 1;
        VkImage_T Plane;
        if (Image->Volume)
        {
            // A 3D RTV selects W directly, but SM4 subpass loads need
            // a 2D SRV. Transfer the selected slice without conversion.
            Plane.Device = Image->Device;
            Plane.Size = Image->Extent(Target.Level);
            Plane.Format = Image->Format;
            Plane.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
            auto Status = CreateTexture(Plane);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
            ImageCopy Copy;
            Copy.Image = Image;
            Copy.Memory = Image->Memory;
            Copy.Region.extent = Plane.Size;
            Copy.Level = Target.Level;
            Copy.Pitch = Plane.Size.width * Plane.Bytes();
            Copy.Slice = Target.Slice;
            Copy.Offset = Image->MipOffset(Copy.Level) +
                Copy.Slice * Copy.Pitch * Plane.Size.height;
            Copy.Read = true;
            Status = CopyImage(Copy);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
            Copy.Image = &Plane;
            Copy.Read = false;
            Copy.Level = Copy.Slice = 0;
            Status = CopyImage(Copy);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
            Read.Image = &Plane;
            Read.Base = 0;
        }
        else if ((State.Pass->Feedback & (1u << Source.Image)) &&
            Read.Image == Target.Image)
        {
            // SRV and output cannot alias in D3D. Take the snapshot after
            // preceding clears and dependencies, not at pass creation.
            auto Status = VK_SUCCESS;
            if (Read.Image->Samples == VK_SAMPLE_COUNT_1_BIT)
            {
                Status = SnapshotInput(*Read.Image, Plane);
            }
            else
            {
                Plane.Device = Image->Device;
                Plane.Format = Read.Image->Format;
                Plane.Samples = Read.Image->Samples;
                Plane.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
                Plane.Size = Read.Image->Extent(Target.Level);
                Status = CreateTexture(Plane);
                if (Status == VK_SUCCESS)
                {
                    TextureCopy Copy;
                    Copy.Source = Read.Image;
                    Copy.Target = &Plane;
                    Copy.Region.extent = { Plane.Size.width, Plane.Size.height,
                        1 };
                    Status = ResolveImage(Copy);
                }
            }
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
            Read.Image = &Plane;
            Trace("Subpass snapshot index=%u attachment=%u", Source.Image,
                Ref.attachment);
        }
        auto Result = CreateSampleView(Read);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        Constants.Attachments[N] = Read.Sample;
        Trace(
            "Subpass input index=%u attachment=%u t%u aspect=%u",
            Source.Image,
            Ref.attachment,
            FirstAttachment + N,
            Aspect);
    }
    // Internal image transfers can use a temporary framebuffer without a
    // logical device. Missing cache storage never prevents a draw.
    if (auto Device = State.Frame->Device)
    {
        if (!Device->Draws)
        {
            Device->Draws.reset(new (std::nothrow) DrawCache);
        }
        Constants.Cache = Device->Draws.get();
    }
    // Array and depth projections can draw and clear native state. Finish
    // them before binding any constant buffers or read-only resources.
    auto Status = PrepareStage(Native, State, &Pipeline->VertexMap,
        Constants.Cache, Constants.Vertex);
    if (Status == VK_SUCCESS)
    {
        Status = PrepareStage(Native, State, Pipeline, Constants.Cache,
            Constants.Pixel);
    }
    if (Status != VK_SUCCESS)
    {
        return Status;
    }
    for (uint32_t N = 0; N < Pipeline->LoadCount; ++N)
    {
        BindReadOnly(Native, FirstAttachment + N,
            Constants.Attachments[N].Get());
    }
    if (Command.CoverageSource)
    {
        BindReadOnly(Native, CoverageSlot, Command.CoverageSource);
    }
    if (Command.FragmentExtent)
    {
        auto Result = SetConstants(Native, Constants, BlendSlot,
            Command.FragmentExtent, 4 * sizeof(uint32_t));
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    if (Command.CoverageBit)
    {
        auto Result = SetConstants(Native, Constants, BlendSlot,
            &Command.CoverageBit, sizeof(Command.CoverageBit));
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    if (Pipeline->LineGeometry)
    {
        auto const& View = State.Viewport;
        float Size[4] = { View.width, View.height };
        auto Result = PrepareConstants(Native, Constants.Cache,
            Constants.LineViewport, Size, sizeof(Size));
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        Trace("Line rectangle viewport=%gx%g samples=4", Size[0], Size[1]);
    }
    if (Pipeline->VertexBase || Pipeline->ViewportDirections)
    {
        // Native IA offsets affect fetches, not the SM4 system IDs.
        uint32_t Base[] = { Command.Indexed ?
            static_cast<uint32_t>(Command.BaseVertex) : Command.First,
            Command.FirstInstance,
            State.Viewport.minDepth > State.Viewport.maxDepth ? 1u : 0u,
            State.ReverseY ? 1u : 0u };
        VkResult Result = PrepareConstants(Native, Constants.Cache,
            Constants.VertexBase, Base, sizeof(Base));
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        if (Pipeline->VertexBase)
        {
            Trace("Vertex base=%d instance=%u indexed=%u",
                static_cast<int32_t>(Base[0]), Base[1],
                Command.Indexed ? 1u : 0u);
        }
    }
    if (Pipeline->SeparateAlpha)
    {
        VkResult Result = SetConstants(Native, Constants, BlendSlot,
            State.Blend, sizeof(State.Blend));
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    uint32_t Sizes[BindingCount] = {};
    for (uint32_t I = 0; I < Pipeline->InputCount; ++I)
    {
        auto const& Source = Pipeline->Inputs[I];
        auto Set = State.Descriptors[Source.Set];
        StorageSpan Span;
        VkResult Result = ::GetStorageSpan(
            Set,
            Source.Binding,
            Source.Element,
            Span,
            State.Dynamic[Source.Set],
            false,
            Source.Half);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        auto Index = Set->Layout.FirstSlot[Source.Binding] + Source.Element;
        uint8_t Zero[4] = {};
        Sizes[I] = Span.Bytes;
        uint32_t Bytes = Span.Bytes ? Span.Bytes : sizeof(Zero);
        for (uint32_t Page = 0; Page < StoragePages; ++Page)
        {
            auto Offset = Page * PartBytes;
            if (Offset >= Bytes)
            {
                break;
            }
            VkBufferView_T Read;
            Read.Buffer = FromHandle<VkBuffer_T>(Set->Buffers[Index].buffer);
            Read.Bytes = std::min(PartBytes, Bytes - Offset);
            Read.Format = Source.Half ? VK_FORMAT_R16_UINT : VK_FORMAT_R32_UINT;
            Result = CreateTexels(Native, Read);
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
            auto Data = Span.Bytes ? Span.Data + Offset : Zero;
            Upload(Native, Read.Native, 0, Read.Bytes, Data);
            Constants.Reads[I][Page] = Read.View;
            auto Register = Page ? PageSlot(I, Page) : FirstRead + I;
            BindReadOnly(Native, Register, Read.View.Get());
        }
        Trace("Graphics storage t%u bytes=%u", FirstRead + I, Span.Bytes);
    }
    if (Pipeline->BufferInfo)
    {
        VkBufferView_T Table;
        Table.Format = VK_FORMAT_R32_UINT;
        Table.Bytes = sizeof(Sizes);
        auto Result = CreateTexels(Native, Table);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        Upload(Native, Table.Native, 0, Table.Bytes, Sizes);
        Constants.StorageSizes = Table.View;
        BindReadOnly(Native, StorageSizeSlot, Table.View.Get());
        Trace("Graphics storage sizes t%u", StorageSizeSlot);
    }
    return VK_SUCCESS;
}

VkResult Yukari::PrepareStage(
    NativeDevice const& Native,
    GraphicsState const& State,
    StageMap const* Pipeline,
    DrawCache* Cache,
    StageViews& Constants)
{
    SamplingTable Table;
    for (uint32_t N = 0; N < Pipeline->SamplerCount; ++N)
    {
        auto const& Source = Pipeline->Samplers[N];
        auto Set = State.Descriptors[Source.Set];
        if (!Set)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        auto Index = Set->Layout.FirstSlot[Source.Binding] + Source.Element;
        auto Fixed = Set->Layout.Immutable[Index];
        auto Sampler = FromHandle<VkSampler_T>(Fixed ? Fixed :
            Set->Images[Index].sampler);
        auto Slot = SamplerSlots - N - 1;
        auto Mask = Pipeline->PointMask | Pipeline->CoordinateMask;
        if (!Sampler || (Sampler->Unnormalized && !(Mask & (1u << Slot))))
        {
            return VK_ERROR_DEVICE_LOST;
        }
        Table.States[Slot] = Sampler->Point;
        Constants.Samplers[Slot] = Sampler->State;
        Trace("Graphics sampler s%u immutable=%u element=%u", Slot,
            Fixed ? 1u : 0u, Source.Element);
    }
    for (uint32_t Slot = 0; Slot < SamplerSlots; ++Slot)
    {
        if (Slot < Pipeline->UniformCount)
        {
            auto const& Source = Pipeline->Uniforms[Slot];
            StorageSpan Data;
            VkResult Result = ::GetUniform(State.Descriptors[Source.Set],
                Source, Data, State.Dynamic[Source.Set]);
            if (Result == VK_SUCCESS)
            {
                Result = PrepareConstants(Native, Cache,
                    Constants.Buffers[Slot], Data.Data, Data.Bytes);
            }
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
            Trace("Uniform slot=%u bytes=%u", Slot, Data.Bytes);
        }
        if (Slot < Pipeline->SampleCount &&
            Pipeline->Samples[Slot].Set != SetCount)
        {
            auto const& Source = Pipeline->Samples[Slot];
            auto Set = State.Descriptors[Source.Set];
            if (!Set)
            {
                return VK_ERROR_DEVICE_LOST;
            }
            auto Type = Set->Layout.Bindings[Source.Binding].descriptorType;
            auto First = Set->Layout.FirstSlot[Source.Binding] + Source.Element;
            if (Type == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER ||
                Type == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)
            {
                Constants.Direct = false;
                auto Texels = FromHandle<VkBufferView_T>(Set->Texels[First]);
                if (!Texels || !Texels->View || (Type ==
                    VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER &&
                    Components(Texels->Format) !=
                        Pipeline->SampleFormats[Slot]))
                {
                    return VK_ERROR_DEVICE_LOST;
                }
                auto Buffer = Texels->Buffer;
                if (Buffer->Memory->AccessMirror() != VK_SUCCESS)
                {
                    return VK_ERROR_DEVICE_LOST;
                }
                ::UploadTexels(Native, *Texels);
                Table.Views[Slot][1] = Texels->Bytes /
                    TexelBytes(Texels->Format);
                Constants.Views[Slot] = Texels->View;
                Trace("Uniform texel slot=%u bytes=%u", Slot, Texels->Bytes);
                continue;
            }
            if (Type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
                Type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
                (Pipeline->SeparateImages & (1u << Slot)))
            {
                Constants.Direct = false;
                auto const& Info = Set->Images[First];
                auto Image = FromHandle<VkImageView_T>(Info.imageView);
                bool Storage = Type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                auto Usage = Storage ? VK_IMAGE_USAGE_STORAGE_BIT :
                    VK_IMAGE_USAGE_SAMPLED_BIT;
                if (!Image || Image->Type != Pipeline->Dimensions[Slot] ||
                    !::ValidSample(*Image, Info.imageLayout, Usage) ||
                    (Storage && (Image->Count != 1 ||
                        !::SameImageClass(Image->Image->Format,
                            Pipeline->SampleFormats[Slot]))))
                {
                    return VK_ERROR_DEVICE_LOST;
                }
                auto View = *Image;
                if (!View.Sample && Storage)
                {
                    auto Result = View.Image->Volume ? SampleVolume(View) :
                        CreateSampleView(View);
                    if (Result != VK_SUCCESS)
                    {
                        return Result;
                    }
                }
                if (!View.Sample || ::SampleBinding(View, *Pipeline, Slot,
                    Constants.Views[Slot]) != VK_SUCCESS)
                {
                    return VK_ERROR_DEVICE_LOST;
                }
                Table.Bind(Slot, View);
                Trace("Graphics image t%u format=%u storage=%u", Slot,
                    View.Image->Format, Storage ? 1u : 0u);
                continue;
            }
            auto Length = Pipeline->ArrayLength[Slot];
            auto Count = Length ? Length : 1u;
            if (Count > Set->Layout.Bindings[Source.Binding].descriptorCount)
            {
                return VK_ERROR_DEVICE_LOST;
            }
            VkImageView_T* Views[ArrayTextures] = {};
            VkSampler_T* Samplers[ArrayTextures] = {};
            auto Base = Pipeline->ArrayBase[Slot];
            bool Shared = Base + Length > SamplerSlots;
            for (uint32_t I = 0; I < Count; ++I)
            {
                auto const& Info = Set->Images[First + I];
                auto View = FromHandle<VkImageView_T>(Info.imageView);
                auto Fixed = Set->Layout.Immutable[First + I];
                auto StateObject = FromHandle<VkSampler_T>(Fixed ? Fixed :
                    Info.sampler);
                auto Mask = Pipeline->PointMask | Pipeline->CoordinateMask;
                auto SamplerSlot = Length && !Shared ? Base + I : Slot;
                if (!View || !View->Sample || !StateObject ||
                    (StateObject->Unnormalized &&
                        !(Mask & (1u << SamplerSlot))) ||
                    !::ValidSample(*View, Info.imageLayout))
                {
                    return VK_ERROR_DEVICE_LOST;
                }
                if (Pipeline->SingleLevel)
                {
                    auto Modes = StateObject->Point.Modes;
                    if (View->Count != 1 || ((Modes ^ (Modes >> 1)) &
                        (1u << 14)))
                    {
                        Trace("Loop sampling requires one mip and equal "
                            "minification and magnification filters");
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    Trace("Single-level loop sampling mip=%u linear=%u",
                        View->Base, (Modes >> 14) & 1u);
                }
                // Refreshing projected or linear views can change native
                // bindings. Do not carry state across those draws.
                if (View->Original || View->Array || View->Image->Linear)
                {
                    Constants.Direct = false;
                }
                auto Texture = Length ? Base + I : Slot;
                auto Result = ::SampleBinding(*View, *Pipeline, Texture,
                    Constants.Views[Texture]);
                if (Result != VK_SUCCESS)
                {
                    return Result;
                }
                // Both D3D runtimes intern identical sampler descriptions.
                if (Shared && I && Samplers[0]->State.Get() !=
                    StateObject->State.Get())
                {
                    Trace("Distinct array sampler states unsupported");
                    return VK_ERROR_DEVICE_LOST;
                }
                Table.Bind(Texture, *View);
                Table.States[SamplerSlot] = StateObject->Point;
                Samplers[I] = StateObject;
                Views[I] = View;
            }
            if (Length)
            {
                auto States = Shared ? 1u : Length;
                for (uint32_t I = 0; I < States; ++I)
                {
                    Constants.Samplers[(Shared ? Slot : Base) + I] =
                        Samplers[I]->State;
                }
                Trace("Pixel array slot=%u textures=%u states=%u", Slot,
                    Length, States);
            }
            else
            {
                Constants.Samplers[Slot] = Samplers[0]->State;
                Trace("Sample slot=%u format=%u", Slot, Views[0]->Image->Format);
            }
        }
    }
    if (Pipeline->PointMask || Pipeline->ViewTable)
    {
        Table.Raster[0] = State.Frame->Size.width;
        Table.Raster[1] = State.Frame->Size.height;
        Table.Raster[2] = State.ViewIndex;
        Table.Viewport[0] = State.Viewport.x;
        Table.Viewport[1] = State.Viewport.y;
        Table.Viewport[2] = State.Viewport.width;
        Table.Viewport[3] = State.Viewport.height;
        auto Result = ::UploadPointStates(Native, Pipeline->PointMask,
            Table, Constants.PointStates, Cache);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    return VK_SUCCESS;
}
