/*
 * PROJECT:    Yukari
 * FILE:       Properties2.cpp
 * PURPOSE:    Extensible physical device queries and their promoted forms
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include <Mile.Project.Version.h>
#include <cstring>

namespace
{
    template<typename T>
    T& ClearProperties(VkBaseOutStructure* Next)
    {
        auto& Value = *reinterpret_cast<T*>(Next);
        auto Type = Value.sType;
        auto Tail = Value.pNext;
        Value = {};
        Value.sType = Type;
        Value.pNext = Tail;
        return Value;
    }

    template<typename T>
    void SetIdentity(VkPhysicalDevice Device, T& Id)
    {
        auto const& Desc = Device->Description;
        static_assert(sizeof(Desc.AdapterLuid) == VK_LUID_SIZE);
        ::memcpy(Id.deviceLUID, &Desc.AdapterLuid, VK_LUID_SIZE);
        Id.deviceLUIDValid = Device->IdentityKnown ? VK_TRUE : VK_FALSE;
        Id.deviceNodeMask = Id.deviceLUIDValid ? 1u : 0u;
        uint32_t Identity[] = { Desc.VendorId, Desc.DeviceId,
            Desc.AdapterLuid.LowPart,
            static_cast<uint32_t>(Desc.AdapterLuid.HighPart) };
        static_assert(sizeof(Identity) == VK_UUID_SIZE);
        ::memcpy(Id.deviceUUID, Identity, sizeof(Identity));
        // The two native drivers cannot exchange device objects.
        uint8_t const Driver[] = { 0xb9, 0x50, 0x6c, 0x0a, 0xc0, 0x83,
            0x4b, 0x0f, 0x8e, 0xb2, 0xd8, 0x0e, 0x3f, 0x47, 0xef,
            Yukari::Backend.DriverUuidSuffix };
        static_assert(sizeof(Driver) == VK_UUID_SIZE);
        ::memcpy(Id.driverUUID, Driver, VK_UUID_SIZE);
    }

    void SetProperties(VkPhysicalDevice Device, VkBaseOutStructure* Next)
    {
        switch (Next->sType)
        {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES:
        {
            auto& Driver = ::ClearProperties<
                VkPhysicalDeviceDriverProperties>(Next);
            // Leave conformanceVersion zero until conformance is achieved.
            Driver.driverID = Yukari::DriverId;
            ::strcpy_s(Driver.driverName, "Yukari");
            ::strcpy_s(Driver.driverInfo, MILE_PROJECT_DOT_VERSION_UTF8_STRING
                MILE_PROJECT_VERSION_TAG_UTF8_STRING);
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES:
            ::SetIdentity(Device,
                ::ClearProperties<VkPhysicalDeviceIDProperties>(Next));
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES:
        {
            auto& Limits = ::ClearProperties<
                VkPhysicalDeviceMaintenance3Properties>(Next);
            Limits.maxPerSetDescriptors = Yukari::DescriptorSlots;
            Limits.maxMemoryAllocationSize = Yukari::MaxResourceBytes;
            Yukari::Trace("Maintenance3 descriptors=%u allocation=%llu",
                Limits.maxPerSetDescriptors, Limits.maxMemoryAllocationSize);
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES:
        {
            auto& Views = ::ClearProperties<
                VkPhysicalDeviceMultiviewProperties>(Next);
            Views.maxMultiviewViewCount = Yukari::MaxViews;
            Views.maxMultiviewInstanceIndex = INT32_MAX;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES:
        {
            auto& Group = ::ClearProperties<
                VkPhysicalDeviceSubgroupProperties>(Next);
            if (Device->Compute != Yukari::ComputeMode::Unavailable)
            {
                Group.subgroupSize = Yukari::SubgroupWidth;
                Group.supportedStages = VK_SHADER_STAGE_COMPUTE_BIT;
                Group.supportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT |
                    VK_SUBGROUP_FEATURE_ARITHMETIC_BIT;
                Yukari::Trace("Subgroup width=%u stages=%u operations=%u",
                    Group.subgroupSize, Group.supportedStages,
                    Group.supportedOperations);
            }
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_PROPERTIES:
            ::ClearProperties<VkPhysicalDeviceProtectedMemoryProperties>(Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_POINT_CLIPPING_PROPERTIES:
            ::ClearProperties<VkPhysicalDevicePointClippingProperties>(Next)
                .pointClippingBehavior = VK_POINT_CLIPPING_BEHAVIOR_ALL_CLIP_PLANES;
            break;
        default:
            break;
        }
    }
}

// Preserve sType, pNext and unrelated extension structures.
static void QueryFeatures(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceFeatures2* pFeatures)
{
    ::vkGetPhysicalDeviceFeatures(physicalDevice, &pFeatures->features);
    auto Next = static_cast<VkBaseOutStructure*>(pFeatures->pNext);
    for (; Next; Next = Next->pNext)
    {
        if (Next->sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES)
        {
            using Control = VkPhysicalDevicePipelineCreationCacheControlFeatures;
            reinterpret_cast<Control*>(Next)->pipelineCreationCacheControl =
                VK_TRUE;
        }
        switch (Next->sType)
        {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES:
            ::ClearProperties<VkPhysicalDeviceHostQueryResetFeatures>(Next)
                .hostQueryReset = VK_TRUE;
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES:
            ::ClearProperties<VkPhysicalDevice16BitStorageFeatures>(Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES:
            ::ClearProperties<VkPhysicalDeviceVariablePointersFeatures>(Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES:
            ::ClearProperties<VkPhysicalDeviceMultiviewFeatures>(Next)
                .multiview = VK_TRUE;
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES:
            ::ClearProperties<VkPhysicalDeviceProtectedMemoryFeatures>(Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES:
            ::ClearProperties<VkPhysicalDeviceSamplerYcbcrConversionFeatures>(
                Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES:
            ::ClearProperties<VkPhysicalDeviceShaderDrawParametersFeatures>(
                Next);
            break;
        default:
            continue;
        }
        if (Next == pFeatures->pNext && !Next->pNext)
        {
            Yukari::Trace("Single feature query type=%u", Next->sType);
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures2KHR(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceFeatures2* pFeatures)
{
    Yukari::Trace("vkGetPhysicalDeviceFeatures2KHR");
    ::QueryFeatures(physicalDevice, pFeatures);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures2(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceFeatures2* pFeatures)
{
    Yukari::Trace("vkGetPhysicalDeviceFeatures2 core");
    ::QueryFeatures(physicalDevice, pFeatures);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceProperties2* pProperties)
{
    ::vkGetPhysicalDeviceProperties2KHR(physicalDevice, pProperties);
    auto Version = pProperties->properties.apiVersion;
    Yukari::Trace("vkGetPhysicalDeviceProperties2 core api=%u.%u.%u",
        VK_API_VERSION_MAJOR(Version), VK_API_VERSION_MINOR(Version),
        VK_API_VERSION_PATCH(Version));
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2KHR(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceProperties2* pProperties)
{
    ::vkGetPhysicalDeviceProperties(physicalDevice, &pProperties->properties);
    auto Next = static_cast<VkBaseOutStructure*>(pProperties->pNext);
    for (; Next; Next = Next->pNext)
    {
        ::SetProperties(physicalDevice, Next);
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties2KHR(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceMemoryProperties2* pMemoryProperties)
{
    ::vkGetPhysicalDeviceMemoryProperties(
        physicalDevice,
        &pMemoryProperties->memoryProperties);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties2KHR(
    VkPhysicalDevice physicalDevice,
    uint32_t* pQueueFamilyPropertyCount,
    VkQueueFamilyProperties2* pQueueFamilyProperties)
{
    // Exactly one family. Do not dereference a zero-capacity output array.
    if (pQueueFamilyProperties && !*pQueueFamilyPropertyCount)
    {
        return;
    }
    ::vkGetPhysicalDeviceQueueFamilyProperties(
        physicalDevice,
        pQueueFamilyPropertyCount,
        pQueueFamilyProperties ?
            &pQueueFamilyProperties[0].queueFamilyProperties : nullptr);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFormatProperties2KHR(
    VkPhysicalDevice physicalDevice,
    VkFormat format,
    VkFormatProperties2* pFormatProperties)
{
    ::vkGetPhysicalDeviceFormatProperties(
        physicalDevice,
        format,
        &pFormatProperties->formatProperties);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceImageFormatProperties2KHR(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceImageFormatInfo2 const* pImageFormatInfo,
    VkImageFormatProperties2* pImageFormatProperties)
{
    auto const& Info = *pImageFormatInfo;
    auto& Properties = pImageFormatProperties->imageFormatProperties;
    VkExternalMemoryHandleTypeFlags Handle = 0;
    auto Next = static_cast<VkBaseInStructure const*>(Info.pNext);
    for (; Next; Next = Next->pNext)
    {
        if (Next->sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO)
        {
            Handle = reinterpret_cast<
                VkPhysicalDeviceExternalImageFormatInfo const*>(
                    Next)->handleType;
        }
    }
    VkResult Result = VK_ERROR_FORMAT_NOT_SUPPORTED;
    if (Handle)
    {
        Properties = {};
    }
    else
    {
        Result = ::vkGetPhysicalDeviceImageFormatProperties(
            physicalDevice,
            Info.format,
            Info.type,
            Info.tiling,
            Info.usage,
            Info.flags,
            &Properties);
    }
    if (Handle || Yukari::TraceImageUsage(Info.type, Info.usage, Info.flags) ||
        (Info.format >= VK_FORMAT_G8B8G8R8_422_UNORM &&
            Info.format <= VK_FORMAT_G16_B16_R16_3PLANE_444_UNORM))
    {
        bool Empty = !Properties.maxExtent.width &&
            !Properties.maxExtent.height &&
            !Properties.maxExtent.depth &&
            !Properties.maxMipLevels &&
            !Properties.maxArrayLayers &&
            !Properties.sampleCounts &&
            !Properties.maxResourceSize;
        Yukari::Trace(
            "Image format2 handle=%u format=%u type=%u tiling=%u "
            "usage=%u flags=%u result=%d empty=%u",
            Handle,
            Info.format,
            Info.type,
            Info.tiling,
            Info.usage,
            Info.flags,
            Result,
            Empty ? 1u : 0u);
    }
    return Result;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceSparseImageFormatProperties2KHR(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceSparseImageFormatInfo2 const* pFormatInfo,
    uint32_t* pPropertyCount,
    VkSparseImageFormatProperties2* pProperties)
{
    // The core query never returns any sparse formats.
    UNREFERENCED_PARAMETER(pProperties);
    ::vkGetPhysicalDeviceSparseImageFormatProperties(
        physicalDevice,
        pFormatInfo->format,
        pFormatInfo->type,
        pFormatInfo->samples,
        pFormatInfo->usage,
        pFormatInfo->tiling,
        pPropertyCount,
        nullptr);
}
