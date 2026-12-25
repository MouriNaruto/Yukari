/*
 * PROJECT:    Yukari
 * FILE:       Vulkan11.cpp
 * PURPOSE:    Vulkan 1.1 single-device operations
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include <cstring>

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceVersion(
    uint32_t* pApiVersion)
{
    *pApiVersion = Yukari::ApiVersion;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue2(
    VkDevice device,
    VkDeviceQueueInfo2 const* pQueueInfo,
    VkQueue* pQueue)
{
    if (pQueueInfo->flags)
    {
        *pQueue = VK_NULL_HANDLE;
        return;
    }
    ::vkGetDeviceQueue(device, pQueueInfo->queueFamilyIndex,
        pQueueInfo->queueIndex, pQueue);
    Yukari::Trace("vkGetDeviceQueue2 family=%u index=%u valid=%u",
        pQueueInfo->queueFamilyIndex, pQueueInfo->queueIndex, *pQueue ? 1u : 0u);
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceGroupPeerMemoryFeatures(
    VkDevice device,
    uint32_t heapIndex,
    uint32_t localDeviceIndex,
    uint32_t remoteDeviceIndex,
    VkPeerMemoryFeatureFlags* pPeerMemoryFeatures)
{
    UNREFERENCED_PARAMETER(device);
    // There are no distinct peers in the single-device group.
    *pPeerMemoryFeatures = heapIndex || localDeviceIndex || remoteDeviceIndex ?
        0 : VK_PEER_MEMORY_FEATURE_COPY_SRC_BIT |
            VK_PEER_MEMORY_FEATURE_COPY_DST_BIT |
            VK_PEER_MEMORY_FEATURE_GENERIC_SRC_BIT |
            VK_PEER_MEMORY_FEATURE_GENERIC_DST_BIT;
}

// No external handle type can be imported or exported. Leave the caller's
// structure headers and unrelated output chains intact.
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceExternalBufferProperties(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceExternalBufferInfo const* pExternalBufferInfo,
    VkExternalBufferProperties* pExternalBufferProperties)
{
    UNREFERENCED_PARAMETER(physicalDevice);
    auto& Memory = pExternalBufferProperties->externalMemoryProperties;
    Memory = {};
    Yukari::Trace(
        "External buffer handle=%u flags=%u usage=%u features=%u "
        "export=%u compatible=%u",
        pExternalBufferInfo->handleType,
        pExternalBufferInfo->flags,
        pExternalBufferInfo->usage,
        Memory.externalMemoryFeatures,
        Memory.exportFromImportedHandleTypes,
        Memory.compatibleHandleTypes);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceExternalFenceProperties(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceExternalFenceInfo const* pExternalFenceInfo,
    VkExternalFenceProperties* pExternalFenceProperties)
{
    UNREFERENCED_PARAMETER(physicalDevice);
    pExternalFenceProperties->exportFromImportedHandleTypes = 0;
    pExternalFenceProperties->compatibleHandleTypes = 0;
    pExternalFenceProperties->externalFenceFeatures = 0;
    Yukari::Trace(
        "External fence handle=%u features=%u export=%u compatible=%u",
        pExternalFenceInfo->handleType,
        pExternalFenceProperties->externalFenceFeatures,
        pExternalFenceProperties->exportFromImportedHandleTypes,
        pExternalFenceProperties->compatibleHandleTypes);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceExternalSemaphoreProperties(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceExternalSemaphoreInfo const* pExternalSemaphoreInfo,
    VkExternalSemaphoreProperties* pExternalSemaphoreProperties)
{
    UNREFERENCED_PARAMETER(physicalDevice);
    pExternalSemaphoreProperties->exportFromImportedHandleTypes = 0;
    pExternalSemaphoreProperties->compatibleHandleTypes = 0;
    pExternalSemaphoreProperties->externalSemaphoreFeatures = 0;
    auto Type = VK_SEMAPHORE_TYPE_BINARY;
    auto Next = static_cast<VkBaseInStructure const*>(
        pExternalSemaphoreInfo->pNext);
    for (; Next; Next = Next->pNext)
    {
        if (Next->sType == VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO)
        {
            Type = reinterpret_cast<VkSemaphoreTypeCreateInfo const*>(
                Next)->semaphoreType;
            break;
        }
    }
    Yukari::Trace(
        "External semaphore handle=%u type=%u features=%u export=%u "
        "compatible=%u",
        pExternalSemaphoreInfo->handleType,
        Type,
        pExternalSemaphoreProperties->externalSemaphoreFeatures,
        pExternalSemaphoreProperties->exportFromImportedHandleTypes,
        pExternalSemaphoreProperties->compatibleHandleTypes);
}

namespace
{
    void DedicatedRequirements(VkMemoryRequirements2* Requirements)
    {
        auto Next = static_cast<VkBaseOutStructure*>(Requirements->pNext);
        for (; Next; Next = Next->pNext)
        {
            if (Next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS)
            {
                auto Info = reinterpret_cast<VkMemoryDedicatedRequirements*>(
                    Next);
                Info->prefersDedicatedAllocation = VK_FALSE;
                Info->requiresDedicatedAllocation = VK_FALSE;
                auto const& Data = Requirements->memoryRequirements;
                Yukari::Trace("Dedicated requirements bytes=%llu "
                    "types=0x%X prefers=%u requires=%u", Data.size,
                    Data.memoryTypeBits, Info->prefersDedicatedAllocation,
                    Info->requiresDedicatedAllocation);
            }
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements2(
    VkDevice device,
    VkBufferMemoryRequirementsInfo2 const* pInfo,
    VkMemoryRequirements2* pMemoryRequirements)
{
    ::vkGetBufferMemoryRequirements(device, pInfo->buffer,
        &pMemoryRequirements->memoryRequirements);
    ::DedicatedRequirements(pMemoryRequirements);
    Yukari::Trace("vkGetBufferMemoryRequirements2");
}

VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements2(
    VkDevice device,
    VkImageMemoryRequirementsInfo2 const* pInfo,
    VkMemoryRequirements2* pMemoryRequirements)
{
    ::vkGetImageMemoryRequirements(device, pInfo->image,
        &pMemoryRequirements->memoryRequirements);
    ::DedicatedRequirements(pMemoryRequirements);
    Yukari::Trace("vkGetImageMemoryRequirements2");
}

VKAPI_ATTR void VKAPI_CALL vkGetImageSparseMemoryRequirements2(
    VkDevice device,
    VkImageSparseMemoryRequirementsInfo2 const* pInfo,
    uint32_t* pSparseMemoryRequirementCount,
    VkSparseImageMemoryRequirements2* pSparseMemoryRequirements)
{
    UNREFERENCED_PARAMETER(pSparseMemoryRequirements);
    ::vkGetImageSparseMemoryRequirements(device, pInfo->image,
        pSparseMemoryRequirementCount, nullptr);
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory2(
    VkDevice device,
    uint32_t bindInfoCount,
    VkBindBufferMemoryInfo const* pBindInfos)
{
    Yukari::Trace("vkBindBufferMemory2 count=%u", bindInfoCount);
    for (uint32_t N = 0; N < bindInfoCount; ++N)
    {
        auto const& Info = pBindInfos[N];
        VkResult Result = ::vkBindBufferMemory(device, Info.buffer,
            Info.memory, Info.memoryOffset);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory2(
    VkDevice device,
    uint32_t bindInfoCount,
    VkBindImageMemoryInfo const* pBindInfos)
{
    Yukari::Trace("vkBindImageMemory2 count=%u", bindInfoCount);
    for (uint32_t N = 0; N < bindInfoCount; ++N)
    {
        auto const& Info = pBindInfos[N];
        for (auto Next = static_cast<VkBaseInStructure const*>(Info.pNext);
            Next; Next = Next->pNext)
        {
            if (Next->sType ==
                VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_DEVICE_GROUP_INFO)
            {
                using Group = VkBindImageMemoryDeviceGroupInfo;
                auto Binding = reinterpret_cast<Group const*>(Next);
                if (Binding->splitInstanceBindRegionCount ||
                    Binding->deviceIndexCount > 1 ||
                    (Binding->deviceIndexCount && (!Binding->pDeviceIndices ||
                        Binding->pDeviceIndices[0])))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
            }
            if (Next->sType == VK_STRUCTURE_TYPE_BIND_IMAGE_PLANE_MEMORY_INFO ||
                Next->sType == VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_SWAPCHAIN_INFO_KHR)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
        }
        VkResult Result = ::vkBindImageMemory(device, Info.image,
            Info.memory, Info.memoryOffset);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    return VK_SUCCESS;
}

struct VkDescriptorUpdateTemplate_T
{
    uint32_t Count = 0;

    VkDescriptorUpdateTemplateEntry* Entries()
    {
        return Yukari::GetTail<VkDescriptorUpdateTemplateEntry>(this);
    }
};

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorUpdateTemplate(
    VkDevice device,
    VkDescriptorUpdateTemplateCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkDescriptorUpdateTemplate* pDescriptorUpdateTemplate)
{
    UNREFERENCED_PARAMETER(device);
    *pDescriptorUpdateTemplate = VK_NULL_HANDLE;
    if (pCreateInfo->flags || pCreateInfo->templateType !=
        VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    size_t Count = pCreateInfo->descriptorUpdateEntryCount;
    if (Count > SIZE_MAX / sizeof(VkDescriptorUpdateTemplateEntry))
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    auto Layout = Yukari::FromHandle<VkDescriptorSetLayout_T>(
        pCreateInfo->descriptorSetLayout);
    for (size_t N = 0; N < Count; ++N)
    {
        auto const& Entry = pCreateInfo->pDescriptorUpdateEntries[N];
        uint32_t Binding = Entry.dstBinding;
        uint32_t Element = Entry.dstArrayElement;
        for (uint32_t K = 0; K < Entry.descriptorCount; ++K)
        {
            uint32_t Slot;
            VkDescriptorType Type;
            if (!Layout->Next(Binding, Element, Slot, &Type) ||
                Type != Entry.descriptorType)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
        }
    }
    size_t Bytes = Count * sizeof(VkDescriptorUpdateTemplateEntry);
    auto Template = Yukari::Allocate<VkDescriptorUpdateTemplate_T,
        VkDescriptorUpdateTemplateEntry>(pAllocator,
            VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, Bytes);
    if (!Template)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Template->Count = pCreateInfo->descriptorUpdateEntryCount;
    Yukari::Trace("Descriptor template created entries=%u", Template->Count);
    ::memcpy(Template->Entries(), pCreateInfo->pDescriptorUpdateEntries, Bytes);
    *pDescriptorUpdateTemplate = Yukari::ToHandle<VkDescriptorUpdateTemplate>(
        Template);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorUpdateTemplate(
    VkDevice device,
    VkDescriptorUpdateTemplate descriptorUpdateTemplate,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(Yukari::FromHandle<VkDescriptorUpdateTemplate_T>(
        descriptorUpdateTemplate), pAllocator);
}

VKAPI_ATTR void VKAPI_CALL vkUpdateDescriptorSetWithTemplate(
    VkDevice device,
    VkDescriptorSet descriptorSet,
    VkDescriptorUpdateTemplate descriptorUpdateTemplate,
    void const* pData)
{
    UNREFERENCED_PARAMETER(device);
    auto Set = Yukari::FromHandle<VkDescriptorSet_T>(descriptorSet);
    auto Template = Yukari::FromHandle<VkDescriptorUpdateTemplate_T>(
        descriptorUpdateTemplate);
    auto Data = static_cast<uint8_t const*>(pData);
    for (uint32_t N = 0; N < Template->Count; ++N)
    {
        auto const& Entry = Template->Entries()[N];
        uint32_t Binding = Entry.dstBinding;
        uint32_t Element = Entry.dstArrayElement;
        for (uint32_t K = 0; K < Entry.descriptorCount; ++K)
        {
            uint32_t Slot;
            VkDescriptorType Actual;
            if (!Set->Layout.Next(Binding, Element, Slot, &Actual) ||
                Actual != Entry.descriptorType)
            {
                return;
            }
            auto Source = Data + Entry.offset + K * Entry.stride;
            auto Type = Yukari::BufferType(Entry.descriptorType);
            if (Type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
                Type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
            {
                ::memcpy(&Set->Buffers[Slot], Source,
                    sizeof(VkDescriptorBufferInfo));
            }
            else if (Type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
                Type == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT ||
                Type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
                Type == VK_DESCRIPTOR_TYPE_SAMPLER ||
                Type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
            {
                ::memcpy(&Set->Images[Slot], Source,
                    sizeof(VkDescriptorImageInfo));
            }
            else
            {
                ::memcpy(&Set->Texels[Slot], Source, sizeof(VkBufferView));
            }
        }
    }
    Yukari::Trace("vkUpdateDescriptorSetWithTemplate entries=%u",
        Template->Count);
}

// The optional samplerYcbcrConversion feature is never advertised. No
// conversion handle can be created; null destruction is valid.
VKAPI_ATTR VkResult VKAPI_CALL vkCreateSamplerYcbcrConversion(
    VkDevice device,
    VkSamplerYcbcrConversionCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkSamplerYcbcrConversion* pYcbcrConversion)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(pCreateInfo);
    UNREFERENCED_PARAMETER(pAllocator);
    *pYcbcrConversion = VK_NULL_HANDLE;
    return VK_ERROR_FEATURE_NOT_PRESENT;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySamplerYcbcrConversion(
    VkDevice device,
    VkSamplerYcbcrConversion ycbcrConversion,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(ycbcrConversion);
    UNREFERENCED_PARAMETER(pAllocator);
}
