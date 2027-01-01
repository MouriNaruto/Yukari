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
    void SetIdentity(
        VkPhysicalDevice Device,
        T& Id)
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

    template<typename T>
    void SetDriver(T& Driver)
    {
        // Leave conformanceVersion zero until conformance is achieved.
        Driver.driverID = Yukari::DriverId;
        ::strcpy_s(Driver.driverName, "Yukari");
        ::strcpy_s(Driver.driverInfo, MILE_PROJECT_DOT_VERSION_UTF8_STRING
            MILE_PROJECT_VERSION_TAG_UTF8_STRING);
    }

    template<typename T>
    void SetMultiview(T& Views)
    {
        Views.maxMultiviewViewCount = Yukari::MaxViews;
        Views.maxMultiviewInstanceIndex = INT32_MAX;
    }

    template<typename T>
    void SetMaintenance3(T& Limits)
    {
        Limits.maxPerSetDescriptors = Yukari::DescriptorSlots;
        Limits.maxMemoryAllocationSize = Yukari::MaxResourceBytes;
        Yukari::Trace(
            "Maintenance3 descriptors=%u allocation=%llu",
            Limits.maxPerSetDescriptors,
            Limits.maxMemoryAllocationSize);
    }

    void SetSubgroup(
        VkPhysicalDevice Device,
        VkPhysicalDeviceSubgroupProperties& Group)
    {
        if (Device->Compute != Yukari::ComputeMode::Unavailable)
        {
            Group.subgroupSize = Yukari::SubgroupWidth;
            Group.supportedStages = VK_SHADER_STAGE_COMPUTE_BIT;
            Group.supportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT |
                VK_SUBGROUP_FEATURE_ARITHMETIC_BIT;
            Yukari::Trace(
                "Subgroup width=%u stages=%u operations=%u",
                Group.subgroupSize,
                Group.supportedStages,
                Group.supportedOperations);
        }
    }

    template<typename T>
    void SetFloatControls(T& Controls)
    {
        Controls.denormBehaviorIndependence =
            VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_NONE;
        Controls.roundingModeIndependence =
            VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_NONE;
    }

    template<typename T>
    void SetResolve(T& Limits)
    {
        Limits.supportedDepthResolveModes = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
        Limits.supportedStencilResolveModes = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
        Limits.independentResolveNone = VK_TRUE;
        Yukari::Trace("Depth stencil resolve depth=%u stencil=%u none=%u",
            Limits.supportedDepthResolveModes,
            Limits.supportedStencilResolveModes,
            Limits.independentResolveNone);
    }

    template<typename T>
    void SetTimeline(T& Limits)
    {
        Limits.maxTimelineSemaphoreValueDifference = UINT64_MAX;
        Yukari::Trace(
            "Timeline difference=%llu",
            Limits.maxTimelineSemaphoreValueDifference);
    }

    void SetProperties(
        VkPhysicalDevice Device,
        VkBaseOutStructure* Next)
    {
        switch (Next->sType)
        {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES:
        {
            using Properties = VkPhysicalDeviceVulkan11Properties;
            auto& Info = ::ClearProperties<Properties>(Next);
            ::SetIdentity(Device, Info);
            ::SetMultiview(Info);
            ::SetMaintenance3(Info);
            Info.pointClippingBehavior =
                VK_POINT_CLIPPING_BEHAVIOR_ALL_CLIP_PLANES;
            VkPhysicalDeviceSubgroupProperties Group = {};
            ::SetSubgroup(Device, Group);
            Info.subgroupSize = Group.subgroupSize;
            Info.subgroupSupportedStages = Group.supportedStages;
            Info.subgroupSupportedOperations = Group.supportedOperations;
            Info.subgroupQuadOperationsInAllStages =
                Group.quadOperationsInAllStages;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES:
        {
            using Properties = VkPhysicalDeviceVulkan12Properties;
            auto& Info = ::ClearProperties<Properties>(Next);
            ::SetDriver(Info);
            ::SetFloatControls(Info);
            ::SetResolve(Info);
            ::SetTimeline(Info);
            Info.framebufferIntegerColorSampleCounts = VK_SAMPLE_COUNT_1_BIT;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES:
            ::SetDriver(::ClearProperties<VkPhysicalDeviceDriverProperties>(
                Next));
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES:
        {
            using Properties = VkPhysicalDeviceFloatControlsProperties;
            auto& Info = ::ClearProperties<Properties>(Next);
            ::SetFloatControls(Info);
            Yukari::Trace(
                "Float controls denorm=%u rounding=%u",
                static_cast<uint32_t>(Info.denormBehaviorIndependence),
                static_cast<uint32_t>(Info.roundingModeIndependence));
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES:
            ::ClearProperties<VkPhysicalDeviceDescriptorIndexingProperties>(
                Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES:
            ::SetResolve(::ClearProperties<
                VkPhysicalDeviceDepthStencilResolveProperties>(Next));
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_FILTER_MINMAX_PROPERTIES:
            ::ClearProperties<VkPhysicalDeviceSamplerFilterMinmaxProperties>(
                Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_PROPERTIES:
            ::SetTimeline(::ClearProperties<
                VkPhysicalDeviceTimelineSemaphoreProperties>(Next));
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES:
            ::SetIdentity(
                Device,
                ::ClearProperties<VkPhysicalDeviceIDProperties>(Next));
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES:
        {
            using Properties = VkPhysicalDeviceMaintenance3Properties;
            ::SetMaintenance3(::ClearProperties<Properties>(Next));
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES:
        {
            using Properties = VkPhysicalDeviceMultiviewProperties;
            ::SetMultiview(::ClearProperties<Properties>(Next));
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES:
        {
            using Properties = VkPhysicalDeviceSubgroupProperties;
            ::SetSubgroup(Device, ::ClearProperties<Properties>(Next));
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
    VkPhysicalDeviceVulkan11Features Core11 = {};
    Core11.storageBuffer16BitAccess = VK_TRUE;
    Core11.multiview = VK_TRUE;
    VkPhysicalDeviceVulkan12Features Core12 = {};
    Core12.samplerMirrorClampToEdge = VK_TRUE;
    Core12.drawIndirectCount = VK_TRUE;
    Core12.imagelessFramebuffer = VK_TRUE;
    Core12.uniformBufferStandardLayout = VK_TRUE;
    Core12.shaderSubgroupExtendedTypes = VK_TRUE;
    Core12.separateDepthStencilLayouts = VK_TRUE;
    Core12.subgroupBroadcastDynamicId = VK_TRUE;
    Core12.hostQueryReset = VK_TRUE;
    Core12.timelineSemaphore = VK_TRUE;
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
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES:
            Core11.sType = Next->sType;
            Core11.pNext = Next->pNext;
            *reinterpret_cast<VkPhysicalDeviceVulkan11Features*>(Next) = Core11;
            Yukari::Trace("Vulkan 1.1 features multiview=%u", Core11.multiview);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES:
            Core12.sType = Next->sType;
            Core12.pNext = Next->pNext;
            *reinterpret_cast<VkPhysicalDeviceVulkan12Features*>(Next) = Core12;
            Yukari::Trace("Vulkan 1.2 features imageless=%u uniform=%u "
                "subgroup=%u layouts=%u reset=%u timeline=%u broadcast=%u",
                Core12.imagelessFramebuffer,
                Core12.uniformBufferStandardLayout,
                Core12.shaderSubgroupExtendedTypes,
                Core12.separateDepthStencilLayouts,
                Core12.hostQueryReset,
                Core12.timelineSemaphore,
                Core12.subgroupBroadcastDynamicId);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES:
            ::ClearProperties<VkPhysicalDeviceTimelineSemaphoreFeatures>(Next)
                .timelineSemaphore = Core12.timelineSemaphore;
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES:
            ::ClearProperties<VkPhysicalDeviceHostQueryResetFeatures>(Next)
                .hostQueryReset = Core12.hostQueryReset;
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES:
            ::ClearProperties<VkPhysicalDevice8BitStorageFeatures>(Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES:
            ::ClearProperties<VkPhysicalDeviceShaderAtomicInt64Features>(Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES:
            ::ClearProperties<VkPhysicalDeviceShaderFloat16Int8Features>(Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES:
            ::ClearProperties<VkPhysicalDeviceDescriptorIndexingFeatures>(Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES:
            ::ClearProperties<VkPhysicalDeviceScalarBlockLayoutFeatures>(Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES:
            ::ClearProperties<VkPhysicalDeviceImagelessFramebufferFeatures>(
                Next).imagelessFramebuffer = Core12.imagelessFramebuffer;
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFORM_BUFFER_STANDARD_LAYOUT_FEATURES:
        {
            using Features =
                VkPhysicalDeviceUniformBufferStandardLayoutFeatures;
            auto& Info = ::ClearProperties<Features>(Next);
            Info.uniformBufferStandardLayout =
                Core12.uniformBufferStandardLayout;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_EXTENDED_TYPES_FEATURES:
        {
            using Features =
                VkPhysicalDeviceShaderSubgroupExtendedTypesFeatures;
            auto& Info = ::ClearProperties<Features>(Next);
            Info.shaderSubgroupExtendedTypes =
                Core12.shaderSubgroupExtendedTypes;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES:
        {
            using Features =
                VkPhysicalDeviceSeparateDepthStencilLayoutsFeatures;
            auto& Info = ::ClearProperties<Features>(Next);
            Info.separateDepthStencilLayouts =
                Core12.separateDepthStencilLayouts;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES:
            ::ClearProperties<VkPhysicalDeviceBufferDeviceAddressFeatures>(
                Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES:
            ::ClearProperties<VkPhysicalDeviceVulkanMemoryModelFeatures>(Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES:
            ::ClearProperties<VkPhysicalDevice16BitStorageFeatures>(Next)
                .storageBuffer16BitAccess = Core11.storageBuffer16BitAccess;
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES:
            ::ClearProperties<VkPhysicalDeviceVariablePointersFeatures>(Next);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES:
            ::ClearProperties<VkPhysicalDeviceMultiviewFeatures>(Next)
                .multiview = Core11.multiview;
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
        else if (Next->sType != Core11.sType && Next->sType != Core12.sType)
        {
            Yukari::Trace("Chained feature query type=%u",
                static_cast<uint32_t>(Next->sType));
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

bool Yukari::ViewFormats::Set(
    uint32_t FormatCount,
    VkFormat const* Formats)
{
    this->Count = FormatCount;
    for (uint32_t I = 0; I < FormatCount; ++I)
    {
        auto Index = static_cast<uint32_t>(Formats[I]);
        if (!Index || Index >= this->Allowed.size())
        {
            return false;
        }
        this->Allowed[Index] = true;
    }
    return true;
}

VkResult Yukari::ImageOptions::Query(
    VkPhysicalDevice Device,
    VkFormat Format,
    VkImageType Type,
    VkImageTiling Tiling,
    VkImageUsageFlags Usage,
    VkImageCreateFlags Flags,
    void const* Chain,
    VkImageFormatProperties& Properties)
{
    Properties = {};
    this->DepthUsage = Usage;
    this->StencilUsage = Usage;
    auto Next = static_cast<VkBaseInStructure const*>(Chain);
    for (; Next; Next = Next->pNext)
    {
        if (Next->sType == VK_STRUCTURE_TYPE_IMAGE_STENCIL_USAGE_CREATE_INFO &&
            Format == VK_FORMAT_D32_SFLOAT_S8_UINT)
        {
            using Info = VkImageStencilUsageCreateInfo;
            auto Stencil = reinterpret_cast<Info const*>(Next)->stencilUsage;
            constexpr auto Shared = VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT |
                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
            if (!Stencil || ((Stencil ^ Usage) & Shared))
            {
                return VK_ERROR_FORMAT_NOT_SUPPORTED;
            }
            this->StencilUsage = Stencil;
        }
        if (Next->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO)
        {
            auto List = reinterpret_cast<VkImageFormatListCreateInfo const*>(
                Next);
            if (!(Flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) &&
                List->viewFormatCount > 1)
            {
                return VK_ERROR_FORMAT_NOT_SUPPORTED;
            }
            auto Count = List->viewFormatCount;
            if (!this->Formats.Set(Count, List->pViewFormats))
            {
                return VK_ERROR_FORMAT_NOT_SUPPORTED;
            }
            auto Supported = FormatUsage(Device, Format, Tiling);
            auto Bytes = ColorBytes(Format);
            for (uint32_t I = 0; I < Count; ++I)
            {
                auto View = List->pViewFormats[I];
                if (View == Format)
                {
                    continue;
                }
                bool Compatible = Etc(Format) ?
                    Etc(View) && EtcKind(View) / 2 == EtcKind(Format) / 2 :
                    Bytes && Bytes == ColorBytes(View);
                if (!Compatible)
                {
                    return VK_ERROR_FORMAT_NOT_SUPPORTED;
                }
                Supported |= FormatUsage(Device, View, Tiling);
            }
            auto Requested = Usage & ~VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
            if (Count && (Flags & VK_IMAGE_CREATE_EXTENDED_USAGE_BIT) &&
                (Requested & ~Supported))
            {
                return VK_ERROR_FORMAT_NOT_SUPPORTED;
            }
        }
    }
    return ::vkGetPhysicalDeviceImageFormatProperties(
        Device,
        Format,
        Type,
        Tiling,
        Usage | this->StencilUsage,
        Flags,
        &Properties);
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
        Yukari::ImageOptions Options;
        Result = Options.Query(
            physicalDevice,
            Info.format,
            Info.type,
            Info.tiling,
            Info.usage,
            Info.flags,
            Info.pNext,
            Properties);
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
