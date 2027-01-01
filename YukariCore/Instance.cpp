/*
 * PROJECT:    Yukari
 * FILE:       Instance.cpp
 * PURPOSE:    Vulkan instances and physical device queries
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include <Mile.Project.Version.h>
#include <cstring>

namespace
{
    constexpr VkExtensionProperties g_Extensions[] =
    {
        {
            VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
            VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_SPEC_VERSION
        },
        {
            VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME,
            VK_KHR_DEVICE_GROUP_CREATION_SPEC_VERSION
        },
        { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_SURFACE_SPEC_VERSION },
        {
            VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
            VK_KHR_WIN32_SURFACE_SPEC_VERSION
        }
    };
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceLayerProperties(
    uint32_t* pPropertyCount,
    VkLayerProperties* pProperties)
{
    UNREFERENCED_PARAMETER(pProperties);
    *pPropertyCount = 0;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(
    char const* pLayerName,
    uint32_t* pPropertyCount,
    VkExtensionProperties* pProperties)
{
    if (pLayerName)
    {
        return VK_ERROR_LAYER_NOT_PRESENT;
    }
    constexpr uint32_t Count = ARRAYSIZE(::g_Extensions);
    if (!pProperties)
    {
        *pPropertyCount = Count;
        return VK_SUCCESS;
    }
    if (*pPropertyCount > Count)
    {
        *pPropertyCount = Count;
    }
    for (uint32_t Index = 0; Index < *pPropertyCount; ++Index)
    {
        pProperties[Index] = ::g_Extensions[Index];
    }
    return *pPropertyCount == Count ? VK_SUCCESS : VK_INCOMPLETE;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateInstance(
    VkInstanceCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkInstance* pInstance)
{
    *pInstance = VK_NULL_HANDLE;
    // In ordinary Vulkan 1.1 the application's apiVersion is not a reason
    // to return VK_ERROR_INCOMPATIBLE_DRIVER. The loader negotiates the
    // instance; physical device capabilities remain independent.
    if (pCreateInfo->enabledLayerCount)
    {
        return VK_ERROR_LAYER_NOT_PRESENT;
    }
    bool Properties2 = false;
    bool DeviceGroups = false;
    bool Surface = false;
    bool Win32 = false;
    uint32_t Count = pCreateInfo->enabledExtensionCount;
    for (uint32_t Index = 0; Index < Count; ++Index)
    {
        char const* Name = pCreateInfo->ppEnabledExtensionNames[Index];
        if (!::strcmp(
                Name,
                VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME))
        {
            Properties2 = true;
        }
        else if (!::strcmp(Name, VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME))
        {
            DeviceGroups = true;
        }
        else if (!::strcmp(Name, VK_KHR_SURFACE_EXTENSION_NAME))
        {
            Surface = true;
        }
        else if (!::strcmp(Name, VK_KHR_WIN32_SURFACE_EXTENSION_NAME))
        {
            Win32 = true;
        }
        else
        {
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        }
    }
    VkInstance Instance = Yukari::Allocate<VkInstance_T>(
        pAllocator,
        VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
    if (!Instance)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Instance->Properties2 = Properties2;
    Instance->DeviceGroups = DeviceGroups;
    Instance->Surface = Surface;
    Instance->Win32 = Win32;
    ::set_loader_magic_value(Instance);
    ::set_loader_magic_value(&Instance->PhysicalDevice);
    VkResult Result = Yukari::DiscoverAdapter(&Instance->PhysicalDevice);
    if (Result != VK_SUCCESS)
    {
        Yukari::Free(Instance, pAllocator);
        return Result;
    }
    auto Application = pCreateInfo->pApplicationInfo;
    if (Application && Application->apiVersion)
    {
        Instance->PhysicalDevice.RequestedApi = Application->apiVersion;
    }
    Yukari::TraceModules("instance");
    Yukari::TraceIdentity(
        "vkCreateInstance api=1.%u properties2=%u deviceGroups=%u "
        "surface=%u win32=%u",
        VK_API_VERSION_MINOR(Yukari::ApiVersion), Properties2 ? 1u : 0u,
        DeviceGroups ? 1u : 0u,
        Surface ? 1u : 0u,
        Win32 ? 1u : 0u);
    *pInstance = Instance;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyInstance(
    VkInstance instance,
    VkAllocationCallbacks const* pAllocator)
{
    Yukari::Free(instance, pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDevices(
    VkInstance instance,
    uint32_t* pPhysicalDeviceCount,
    VkPhysicalDevice* pPhysicalDevices)
{
    if (pPhysicalDevices)
    {
        if (!*pPhysicalDeviceCount)
        {
            return VK_INCOMPLETE;
        }
        pPhysicalDevices[0] = &instance->PhysicalDevice;
        Yukari::TraceIdentity("vkEnumeratePhysicalDevices count=1");
    }
    *pPhysicalDeviceCount = 1;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDeviceGroupsKHR(
    VkInstance instance,
    uint32_t* pPhysicalDeviceGroupCount,
    VkPhysicalDeviceGroupProperties* pPhysicalDeviceGroupProperties)
{
    if (pPhysicalDeviceGroupProperties)
    {
        if (!*pPhysicalDeviceGroupCount)
        {
            return VK_INCOMPLETE;
        }
        auto& Group = pPhysicalDeviceGroupProperties[0];
        Group.physicalDeviceCount = 1;
        Group.physicalDevices[0] = &instance->PhysicalDevice;
        Group.subsetAllocation = VK_FALSE;
        Yukari::Trace("vkEnumeratePhysicalDeviceGroupsKHR groups=1 devices=1");
    }
    *pPhysicalDeviceGroupCount = 1;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceLayerProperties(
    VkPhysicalDevice physicalDevice,
    uint32_t* pPropertyCount,
    VkLayerProperties* pProperties)
{
    UNREFERENCED_PARAMETER(physicalDevice);
    return ::vkEnumerateInstanceLayerProperties(pPropertyCount, pProperties);
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(
    VkPhysicalDevice physicalDevice,
    char const* pLayerName,
    uint32_t* pPropertyCount,
    VkExtensionProperties* pProperties)
{
    UNREFERENCED_PARAMETER(physicalDevice);
    if (pLayerName)
    {
        return VK_ERROR_LAYER_NOT_PRESENT;
    }
    constexpr VkExtensionProperties Extensions[] =
    {
        { VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_KHR_SWAPCHAIN_SPEC_VERSION },
        { VK_KHR_MULTIVIEW_EXTENSION_NAME, VK_KHR_MULTIVIEW_SPEC_VERSION },
        {
            VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME,
            VK_KHR_CREATE_RENDERPASS_2_SPEC_VERSION
        },
        {
            VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME,
            VK_KHR_DRAW_INDIRECT_COUNT_SPEC_VERSION
        },
        {
            VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME,
            VK_KHR_DRIVER_PROPERTIES_SPEC_VERSION
        },
        {
            VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME,
            VK_EXT_HOST_QUERY_RESET_SPEC_VERSION
        },
        {
            VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME,
            VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_SPEC_VERSION
        },
        {
            VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME,
            VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_SPEC_VERSION
        },
        {
            VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME,
            VK_KHR_TIMELINE_SEMAPHORE_SPEC_VERSION
        },
        {
            VK_KHR_SHADER_SUBGROUP_EXTENDED_TYPES_EXTENSION_NAME,
            VK_KHR_SHADER_SUBGROUP_EXTENDED_TYPES_SPEC_VERSION
        },
        {
            VK_KHR_16BIT_STORAGE_EXTENSION_NAME,
            VK_KHR_16BIT_STORAGE_SPEC_VERSION
        }
    };
    constexpr uint32_t Count = ARRAYSIZE(Extensions);
    if (!pProperties || *pPropertyCount > Count)
    {
        *pPropertyCount = Count;
    }
    if (pProperties)
    {
        for (uint32_t N = 0; N < *pPropertyCount; ++N)
        {
            pProperties[N] = Extensions[N];
        }
    }
    return *pPropertyCount == Count ? VK_SUCCESS : VK_INCOMPLETE;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceFeatures* pFeatures)
{
    *pFeatures = {};
    if (physicalDevice->Options.ShaderModel() >= 41)
    {
        pFeatures->independentBlend = VK_TRUE;
        pFeatures->imageCubeArray = VK_TRUE;
    }
    pFeatures->robustBufferAccess = VK_TRUE;
    pFeatures->depthBiasClamp = VK_TRUE;
    pFeatures->shaderInt16 = VK_TRUE;
    pFeatures->textureCompressionETC2 = VK_TRUE;
    Yukari::Trace("vkGetPhysicalDeviceFeatures robustBufferAccess=1");
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceProperties* pProperties)
{
    DXGI_ADAPTER_DESC const& Description = physicalDevice->Description;
    *pProperties = {};
    pProperties->apiVersion = Yukari::ApiVersion;
    // The core field has three components. The driver properties query
    // also exposes the revision and optional release tag.
    static_assert(MILE_PROJECT_VERSION_BUILD <= 0xfff);
    pProperties->driverVersion = VK_MAKE_API_VERSION(0,
        MILE_PROJECT_VERSION_MAJOR,
        MILE_PROJECT_VERSION_MINOR,
        MILE_PROJECT_VERSION_BUILD);
    pProperties->vendorID = Description.VendorId;
    pProperties->deviceID = Description.DeviceId;
    constexpr uint8_t CacheId[VK_UUID_SIZE] = {
        0x25, 0x86, 0x9e, 0xcb, 0x10, 0xf1, 0x48, 0x31,
        0x82, 0xc7, 0x28, 0x7a, 0x0a, 0xd3, 0x32, 0xb1 };
    ::memcpy(pProperties->pipelineCacheUUID, CacheId, sizeof(CacheId));
    // Distinguish shader profiles and point/compute programs.
    auto const& Options = physicalDevice->Options;
    auto& Suffix = pProperties->pipelineCacheUUID[VK_UUID_SIZE - 1];
    bool Direct = physicalDevice->Compute == Yukari::ComputeMode::DirectCompute;
    Suffix = Options.ShaderModel() == 50 ? 0xb2 :
        Options.ShaderModel() == 41 ? (Direct ? 0xb3 : 0xb4) :
        Direct ? 0xb5 : 0xb1;
    pProperties->deviceType = physicalDevice->Adapter ?
        VK_PHYSICAL_DEVICE_TYPE_OTHER : VK_PHYSICAL_DEVICE_TYPE_CPU;
    ::memcpy(pProperties->deviceName, physicalDevice->Name,
        sizeof(pProperties->deviceName));

    VkPhysicalDeviceLimits& Limits = pProperties->limits;
    Limits.maxBoundDescriptorSets = Yukari::SetCount;
    // FL10_0 rasterization, texture and mip LOD fractional precision.
    Limits.subPixelPrecisionBits = 8;
    Limits.subTexelPrecisionBits = 6;
    Limits.mipmapPrecisionBits = 6;
    Limits.maxSamplerLodBias = 15.99f;
    Limits.maxSamplerAnisotropy = 1.0f;
    Limits.maxPushConstantsSize = Yukari::PushBytes;
    Limits.maxUniformBufferRange = 65536;
    Limits.maxSamplerAllocationCount = 4096;
    Limits.maxTexelBufferElements = Yukari::MaxTexels;
    Limits.maxPerStageDescriptorUniformBuffers = Yukari::BindingCount;
    // Layout limits span vertex, fragment and compute, each with its own
    // SM4 register map. They are not per-stage activation limits.
    Limits.maxDescriptorSetUniformBuffers = 3 * Yukari::BindingCount;
    Limits.maxDescriptorSetUniformBuffersDynamic = 8;
    Limits.maxPerStageDescriptorSamplers = Yukari::SamplerSlots;
    Limits.maxDescriptorSetSamplers = 3 * Yukari::SamplerSlots;
    Limits.maxPerStageDescriptorSampledImages = Yukari::SamplerSlots;
    Limits.maxDescriptorSetSampledImages = 3 * Yukari::SamplerSlots;
    Limits.maxPerStageDescriptorInputAttachments = Yukari::InputAttachments;
    Limits.maxDescriptorSetInputAttachments = Yukari::InputAttachments;
    Limits.maxPerStageResources = 128;
    auto Samples = [](bool Four) -> VkSampleCountFlags
    {
        return VK_SAMPLE_COUNT_1_BIT | (Four ? VK_SAMPLE_COUNT_4_BIT : 0);
    };
    auto const& Caps = physicalDevice->Samples;
    Limits.sampledImageColorSampleCounts = Samples(Caps.Color);
    Limits.sampledImageIntegerSampleCounts = Samples(Caps.Integer);
    Limits.sampledImageDepthSampleCounts = Samples(Caps.Depth);
    Limits.sampledImageStencilSampleCounts = Samples(Caps.Stencil);
    Limits.maxImageDimension1D = Yukari::MaxExtent;
    Limits.maxImageDimension2D = Yukari::MaxExtent;
    Limits.maxImageDimension3D = Yukari::MaxVolume;
    Limits.maxImageDimensionCube = Yukari::MaxExtent;
    Limits.maxImageArrayLayers = Yukari::MaxLayers;
    Limits.maxFramebufferWidth = Yukari::MaxExtent;
    Limits.maxFramebufferHeight = Yukari::MaxExtent;
    Limits.maxFramebufferLayers = Yukari::MaxLayers;
    Limits.maxColorAttachments = Yukari::ColorSlots;
    Limits.maxFragmentOutputAttachments = Yukari::ColorSlots;
    Limits.maxFragmentCombinedOutputResources = Yukari::ColorSlots;
    Limits.maxSampleMaskWords = 1;
    Limits.framebufferColorSampleCounts = Samples(Caps.Color);
    Limits.framebufferDepthSampleCounts = Samples(Caps.Depth);
    Limits.framebufferStencilSampleCounts = Samples(Caps.Stencil);
    Limits.framebufferNoAttachmentsSampleCounts = Samples(Caps.Color);
    // Leave a register for position on the wider inter-stage interface.
    Limits.maxVertexOutputComponents = Options.ShaderModel() >= 41 ? 124 : 64;
    Limits.maxFragmentInputComponents = Limits.maxVertexOutputComponents;
    Limits.minTexelOffset = -8;
    Limits.maxTexelOffset = 7;
    Limits.lineWidthRange[0] = Limits.lineWidthRange[1] = 1;
    Limits.pointSizeRange[0] = Limits.pointSizeRange[1] = 1;
    Limits.maxViewports = 1;
    Limits.maxViewportDimensions[0] = Yukari::MaxExtent;
    Limits.maxViewportDimensions[1] = Yukari::MaxExtent;
    Limits.viewportBoundsRange[0] = -8192;
    Limits.viewportBoundsRange[1] = 8192;
    // The all-ones R32 index is always a strip cut on FL10_0. Reserve it
    // for primitive restart; fullDrawIndexUint32 remains disabled.
    Limits.maxDrawIndirectCount = 1;
    Limits.maxDrawIndexedIndexValue = (1u << 24) - 1;
    Limits.maxVertexInputAttributes = Options.VertexInputs();
    Limits.maxVertexInputBindings = Options.VertexInputs();
    Limits.maxVertexInputBindingStride = 2048;
    Limits.maxVertexInputAttributeOffset = 2047;
    Limits.maxMemoryAllocationCount = Yukari::AllocationLimit;
    Limits.discreteQueuePriorities = Yukari::QueuePriorities;
    Limits.minMemoryMapAlignment = Yukari::MapAlignment;
    Limits.optimalBufferCopyOffsetAlignment = 1;
    Limits.optimalBufferCopyRowPitchAlignment = 1;
    Limits.minTexelBufferOffsetAlignment = 4;
    Limits.minUniformBufferOffsetAlignment = 1;
    Limits.minStorageBufferOffsetAlignment = 4;
    Limits.bufferImageGranularity = 1;
    Limits.nonCoherentAtomSize = 1;
    if (physicalDevice->Compute != Yukari::ComputeMode::Unavailable)
    {
        Limits.maxStorageBufferRange = Yukari::MaxStorageBytes;
        Limits.maxPerStageDescriptorStorageBuffers = Yukari::BindingCount;
        Limits.maxDescriptorSetStorageBuffers = Yukari::BindingCount;
        Limits.maxDescriptorSetStorageBuffersDynamic = 4;
        Limits.maxPerStageDescriptorStorageImages = Yukari::StorageImages;
        Limits.maxDescriptorSetStorageImages = Yukari::StorageImages;
        Limits.storageImageSampleCounts = VK_SAMPLE_COUNT_1_BIT;
        Limits.maxComputeSharedMemorySize = Yukari::SharedBytes;
        Limits.maxComputeWorkGroupCount[0] = Yukari::MaxGroupCountX;
        Limits.maxComputeWorkGroupCount[1] = Yukari::MaxGroupCountY;
        Limits.maxComputeWorkGroupCount[2] = Yukari::MaxGroupCountZ;
        Limits.maxComputeWorkGroupInvocations = Options.GroupSize();
        Limits.maxComputeWorkGroupSize[0] = Options.GroupSize();
        Limits.maxComputeWorkGroupSize[1] = Options.GroupSize();
        Limits.maxComputeWorkGroupSize[2] = 64;
    }
    Yukari::Trace("vkGetPhysicalDeviceProperties %s", pProperties->deviceName);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties(
    VkPhysicalDevice physicalDevice,
    uint32_t* pQueueFamilyPropertyCount,
    VkQueueFamilyProperties* pQueueFamilyProperties)
{
    bool Compute = physicalDevice->Compute != Yukari::ComputeMode::Unavailable;
    Yukari::Trace(
        "vkGetPhysicalDeviceQueueFamilyProperties transfer=1 compute=%u",
        Compute ? 1u : 0u);
    if (pQueueFamilyProperties)
    {
        if (!*pQueueFamilyPropertyCount)
        {
            return;
        }
        VkQueueFamilyProperties& Family = pQueueFamilyProperties[0];
        Family = {};
        Family.queueFlags = VK_QUEUE_TRANSFER_BIT | VK_QUEUE_GRAPHICS_BIT;
        if (Compute)
        {
            Family.queueFlags |= VK_QUEUE_COMPUTE_BIT;
        }
        Family.queueCount = Yukari::MaxQueues;
        Family.minImageTransferGranularity.width = 1;
        Family.minImageTransferGranularity.height = 1;
        Family.minImageTransferGranularity.depth = 1;
    }
    *pQueueFamilyPropertyCount = 1;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceMemoryProperties* pMemoryProperties)
{
    *pMemoryProperties = {};
    pMemoryProperties->memoryHeapCount = 1;
    pMemoryProperties->memoryHeaps[0].size = physicalDevice->HeapBytes;
    pMemoryProperties->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    // All types share one budget. Keep the strict subset first.
    pMemoryProperties->memoryTypeCount = Yukari::MemoryTypeCount;
    pMemoryProperties->memoryTypes[Yukari::LocalMemory].propertyFlags =
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    pMemoryProperties->memoryTypes[Yukari::VisibleMemory].propertyFlags =
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
        VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    pMemoryProperties->memoryTypes[Yukari::LazyMemory].propertyFlags =
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
        VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFormatProperties(
    VkPhysicalDevice physicalDevice,
    VkFormat format,
    VkFormatProperties* pFormatProperties)
{
    *pFormatProperties = {};
    if (Yukari::TexelBytes(format))
    {
        pFormatProperties->bufferFeatures =
            VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT;
        if (Yukari::StorageTexel(format) &&
            physicalDevice->Compute != Yukari::ComputeMode::Unavailable)
        {
            pFormatProperties->bufferFeatures |=
                VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT;
            if (format == VK_FORMAT_R32_UINT || format == VK_FORMAT_R32_SINT)
            {
                pFormatProperties->bufferFeatures |=
                    VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_ATOMIC_BIT;
            }
        }
    }
    if (Yukari::VertexFormat(format) != DXGI_FORMAT_UNKNOWN)
    {
        pFormatProperties->bufferFeatures |=
            VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT;
    }
    bool Integer = Yukari::IntegerStorage(format);
    bool Float = Yukari::FloatStorage(format);
    if (Yukari::NativeFormat(format) != DXGI_FORMAT_UNKNOWN)
    {
        bool Depth = Yukari::IsDepthFormat(format);
        pFormatProperties->optimalTilingFeatures =
            VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        if (!Integer && (format != VK_FORMAT_R32G32_SFLOAT ||
            physicalDevice->Samples.LinearRG))
        {
            pFormatProperties->optimalTilingFeatures |=
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        }
        if (Yukari::SampleOnlyColor(format))
        {
            pFormatProperties->optimalTilingFeatures &=
                ~VK_FORMAT_FEATURE_BLIT_DST_BIT;
        }
        else
        {
            pFormatProperties->optimalTilingFeatures |= Depth ?
                VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT :
                VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
        }
        if (!Depth && !Float && !Integer && !Yukari::SampleOnlyColor(format))
        {
            pFormatProperties->optimalTilingFeatures |=
                VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
        }
    }
    if (Yukari::StorageImage(format) &&
        physicalDevice->Compute != Yukari::ComputeMode::Unavailable)
    {
        pFormatProperties->optimalTilingFeatures |=
            VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
        if (format == VK_FORMAT_R32_UINT || format == VK_FORMAT_R32_SINT)
        {
            pFormatProperties->optimalTilingFeatures |=
                VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT;
        }
    }
    if (pFormatProperties->optimalTilingFeatures)
    {
        pFormatProperties->optimalTilingFeatures |=
            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if (Yukari::SampleOnlyColor(format) || Yukari::Packed16(format))
        {
            return;
        }
        if (format == VK_FORMAT_D32_SFLOAT_S8_UINT)
        {
            // Both aspects support nearest blits, but not linear tiling.
            return;
        }
        if (!Integer)
        {
            pFormatProperties->linearTilingFeatures |=
                VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        }
        if (format == VK_FORMAT_R8G8B8A8_UNORM ||
            format == VK_FORMAT_R8G8B8A8_SRGB ||
            format == VK_FORMAT_B8G8R8A8_UNORM)
        {
            pFormatProperties->linearTilingFeatures |=
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
        }
        if (format == VK_FORMAT_R8G8B8A8_UINT ||
            format == VK_FORMAT_R16G16B16A16_UINT ||
            format == VK_FORMAT_R32G32B32A32_UINT)
        {
            pFormatProperties->linearTilingFeatures |=
                VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
                VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
        }
    }
}

VkImageUsageFlags Yukari::FormatUsage(
    VkPhysicalDevice PhysicalDevice,
    VkFormat Format,
    VkImageTiling Tiling)
{
    if (Yukari::NativeFormat(Format) == DXGI_FORMAT_UNKNOWN)
    {
        return 0;
    }
    VkFormatProperties Properties = {};
    ::vkGetPhysicalDeviceFormatProperties(PhysicalDevice, Format, &Properties);
    auto Bits = Tiling == VK_IMAGE_TILING_LINEAR ?
        Properties.linearTilingFeatures : Properties.optimalTilingFeatures;
    VkImageUsageFlags Usage = 0;
    if (Bits & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT)
    {
        Usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    if (Bits & VK_FORMAT_FEATURE_TRANSFER_DST_BIT)
    {
        Usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }
    if (Bits & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)
    {
        Usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    }
    if (Bits & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)
    {
        Usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    if (Bits & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)
    {
        Usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    }
    if (Bits & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
    {
        Usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    }
    return Usage;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceImageFormatProperties(
    VkPhysicalDevice physicalDevice,
    VkFormat format,
    VkImageType type,
    VkImageTiling tiling,
    VkImageUsageFlags usage,
    VkImageCreateFlags flags,
    VkImageFormatProperties* pImageFormatProperties)
{
    *pImageFormatProperties = {};
    auto Supported = Yukari::FormatUsage(physicalDevice, format, tiling);
    constexpr VkImageCreateFlags Extended = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
        VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    constexpr VkImageUsageFlags Attachments =
        VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    auto Requested = usage & ~VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
    // Each bit can come from a different view. Depth formats have no
    // peers, and both members of each ETC2/EAC pair have identical uses.
    auto Bytes = Yukari::ColorBytes(format);
    if (Supported &&
        Bytes &&
        (flags & Extended) == Extended &&
        (Requested & ~Supported))
    {
        for (uint32_t I = VK_FORMAT_R4G4_UNORM_PACK8;
            I <= VK_FORMAT_E5B9G9R9_UFLOAT_PACK32; ++I)
        {
            auto View = static_cast<VkFormat>(I);
            if (Yukari::ColorBytes(View) == Bytes)
            {
                Supported |= Yukari::FormatUsage(physicalDevice, View, tiling);
                if (!(Requested & ~Supported))
                {
                    break;
                }
            }
        }
    }
    // A transient image must have an attachment use and no other uses.
    if ((Requested & Attachments) &&
        !(Requested & ~Attachments) &&
        (Supported & Requested))
    {
        Supported |= VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
    }
    auto Original = flags;
    flags &= ~(Extended | VK_IMAGE_CREATE_ALIAS_BIT);
    if (type == VK_IMAGE_TYPE_3D)
    {
        flags &= ~VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    }
    if (!Yukari::IsDepthFormat(format) && !Yukari::Etc(format) && !flags &&
        Yukari::NativeFormat(format) != DXGI_FORMAT_UNKNOWN &&
        tiling == VK_IMAGE_TILING_OPTIMAL && !(usage & ~Supported) &&
        (type == VK_IMAGE_TYPE_3D || type == VK_IMAGE_TYPE_1D))
    {
        constexpr uint32_t Limit = Yukari::MaxVolume;
        pImageFormatProperties->maxExtent = type == VK_IMAGE_TYPE_3D ?
            VkExtent3D{ Limit, Limit, Limit } :
            VkExtent3D{ Yukari::MaxExtent, 1, 1 };
        pImageFormatProperties->maxMipLevels = type == VK_IMAGE_TYPE_3D ?
            9 : 13;
        pImageFormatProperties->maxArrayLayers = type == VK_IMAGE_TYPE_3D ?
            1 : Yukari::MaxLayers;
        pImageFormatProperties->sampleCounts = VK_SAMPLE_COUNT_1_BIT;
        pImageFormatProperties->maxResourceSize = Yukari::MaxResourceBytes;
        return VK_SUCCESS;
    }
    bool Cube = flags == VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT &&
        tiling == VK_IMAGE_TILING_OPTIMAL;
    bool Valid = type == VK_IMAGE_TYPE_2D &&
        Supported &&
        (!flags || Cube) &&
        !(usage & ~Supported) &&
        (tiling == VK_IMAGE_TILING_OPTIMAL || tiling == VK_IMAGE_TILING_LINEAR);
    auto& Limits = *pImageFormatProperties;
    if (Valid)
    {
        Limits.maxExtent.width = Yukari::MaxExtent;
        Limits.maxExtent.height = Yukari::MaxExtent;
        Limits.maxExtent.depth = 1;
        bool Mipmapped = tiling == VK_IMAGE_TILING_OPTIMAL;
        Limits.maxMipLevels = Mipmapped ? 13 : 1;
        Limits.maxArrayLayers =
            tiling == VK_IMAGE_TILING_LINEAR ? 1 : Yukari::MaxLayers;
        Limits.sampleCounts = VK_SAMPLE_COUNT_1_BIT;
        if (Mipmapped && !flags && !(usage & VK_IMAGE_USAGE_STORAGE_BIT) &&
            !Yukari::SampleOnlyColor(format) &&
            physicalDevice->Samples.Four[format])
        {
            Limits.sampleCounts |= VK_SAMPLE_COUNT_4_BIT;
        }
        Limits.maxResourceSize = Yukari::MaxResourceBytes;
    }
    VkResult Result = Valid ? VK_SUCCESS : VK_ERROR_FORMAT_NOT_SUPPORTED;
    if (Yukari::TraceImageUsage(type, usage, Original))
    {
        Yukari::Trace(
            "Image query format=%u tiling=%u usage=%u flags=%u "
            "result=%d levels=%u layers=%u",
            static_cast<uint32_t>(format),
            static_cast<uint32_t>(tiling),
            usage,
            Original,
            Result,
            Limits.maxMipLevels,
            Limits.maxArrayLayers);
    }
    return Result;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceSparseImageFormatProperties(
    VkPhysicalDevice physicalDevice,
    VkFormat format,
    VkImageType type,
    VkSampleCountFlagBits samples,
    VkImageUsageFlags usage,
    VkImageTiling tiling,
    uint32_t* pPropertyCount,
    VkSparseImageFormatProperties* pProperties)
{
    UNREFERENCED_PARAMETER(physicalDevice);
    UNREFERENCED_PARAMETER(format);
    UNREFERENCED_PARAMETER(type);
    UNREFERENCED_PARAMETER(samples);
    UNREFERENCED_PARAMETER(usage);
    UNREFERENCED_PARAMETER(tiling);
    UNREFERENCED_PARAMETER(pProperties);
    *pPropertyCount = 0;
}
