/*
 * PROJECT:    Yukari
 * FILE:       Dispatch.cpp
 * PURPOSE:    Vulkan loader interface and command lookup
 *
 * LICENSE:    The MIT License
 */

#include "YukariCore.h"
#include <cstring>

namespace
{
    struct Entry
    {
        char const* Name;
        PFN_vkVoidFunction Address;
    };

    template<size_t Count>
    PFN_vkVoidFunction Lookup(
        Entry const (&Entries)[Count],
        char const* Name)
    {
        for (Entry const& Command : Entries)
        {
            if (!::strcmp(Name, Command.Name))
            {
                return Command.Address;
            }
        }
        return nullptr;
    }

#define YukariEntry(Name) \
    { #Name, reinterpret_cast<PFN_vkVoidFunction>(::Name) }

    Entry const g_GlobalCommands[] =
    {
        YukariEntry(vkGetInstanceProcAddr),
        YukariEntry(vkCreateInstance),
        YukariEntry(vkEnumerateInstanceExtensionProperties),
        YukariEntry(vkEnumerateInstanceLayerProperties),
        YukariEntry(vkEnumerateInstanceVersion),
    };

    Entry const g_InstanceCommands[] =
    {
        YukariEntry(vkGetInstanceProcAddr),
        YukariEntry(vkDestroyInstance),
        YukariEntry(vkEnumeratePhysicalDevices),
        { "vkEnumeratePhysicalDeviceGroups", reinterpret_cast<
            PFN_vkVoidFunction>(::vkEnumeratePhysicalDeviceGroupsKHR) },
    };

    Entry const g_DeviceGroupCommands[] =
    {
        YukariEntry(vkEnumeratePhysicalDeviceGroupsKHR),
    };

    Entry const g_PhysicalDeviceCommands[] =
    {
        YukariEntry(vkGetPhysicalDeviceFeatures),
        YukariEntry(vkGetPhysicalDeviceProperties),
        YukariEntry(vkGetPhysicalDeviceMemoryProperties),
        YukariEntry(vkGetPhysicalDeviceQueueFamilyProperties),
        YukariEntry(vkGetPhysicalDeviceFormatProperties),
        YukariEntry(vkGetPhysicalDeviceImageFormatProperties),
        YukariEntry(vkGetPhysicalDeviceSparseImageFormatProperties),
        YukariEntry(vkEnumerateDeviceLayerProperties),
        YukariEntry(vkEnumerateDeviceExtensionProperties),
        YukariEntry(vkCreateDevice),
        // The promoted names use the same ABI, but unlike the KHR names
        // they do not require an enabled instance extension.
#define YukariPromoted(Name) \
    { #Name, reinterpret_cast<PFN_vkVoidFunction>(::Name##KHR) }
        YukariEntry(vkGetPhysicalDeviceFeatures2),
        YukariEntry(vkGetPhysicalDeviceProperties2),
        YukariPromoted(vkGetPhysicalDeviceMemoryProperties2),
        YukariPromoted(vkGetPhysicalDeviceQueueFamilyProperties2),
        YukariPromoted(vkGetPhysicalDeviceFormatProperties2),
        YukariPromoted(vkGetPhysicalDeviceImageFormatProperties2),
        YukariPromoted(vkGetPhysicalDeviceSparseImageFormatProperties2),
        YukariEntry(vkGetPhysicalDeviceExternalBufferProperties),
        YukariEntry(vkGetPhysicalDeviceExternalFenceProperties),
        YukariEntry(vkGetPhysicalDeviceExternalSemaphoreProperties),
    };

    Entry const g_Properties2Commands[] =
    {
        YukariEntry(vkGetPhysicalDeviceFeatures2KHR),
        YukariEntry(vkGetPhysicalDeviceProperties2KHR),
        YukariEntry(vkGetPhysicalDeviceMemoryProperties2KHR),
        YukariEntry(vkGetPhysicalDeviceQueueFamilyProperties2KHR),
        YukariEntry(vkGetPhysicalDeviceFormatProperties2KHR),
        YukariEntry(vkGetPhysicalDeviceImageFormatProperties2KHR),
        YukariEntry(vkGetPhysicalDeviceSparseImageFormatProperties2KHR),
    };

    Entry const g_SurfaceCommands[] =
    {
        YukariEntry(vkGetPhysicalDeviceSurfaceSupportKHR),
        YukariEntry(vkGetPhysicalDeviceSurfaceCapabilitiesKHR),
        YukariEntry(vkGetPhysicalDeviceSurfaceFormatsKHR),
        YukariEntry(vkGetPhysicalDeviceSurfacePresentModesKHR),
        YukariEntry(vkGetPhysicalDevicePresentRectanglesKHR),
    };

    Entry const g_Win32Commands[] =
    {
        YukariEntry(vkGetPhysicalDeviceWin32PresentationSupportKHR),
    };

    Entry const g_CreateSurfaceCommands[] =
    {
        YukariEntry(vkCreateWin32SurfaceKHR),
    };

    Entry const g_DestroySurfaceCommands[] =
    {
        YukariEntry(vkDestroySurfaceKHR),
    };

    Entry const g_HostResetCommands[] =
    {
        YukariEntry(vkResetQueryPoolEXT),
    };

    Entry const g_TimelineCommands[] =
    {
        YukariEntry(vkGetSemaphoreCounterValueKHR),
        YukariEntry(vkWaitSemaphoresKHR),
        YukariEntry(vkSignalSemaphoreKHR),
    };

    Entry const g_DrawCountCommands[] =
    {
        YukariEntry(vkCmdDrawIndirectCountKHR),
        YukariEntry(vkCmdDrawIndexedIndirectCountKHR),
    };

    Entry const g_RenderPass2Commands[] =
    {
        YukariEntry(vkCreateRenderPass2KHR),
        YukariEntry(vkCmdBeginRenderPass2KHR),
        YukariEntry(vkCmdNextSubpass2KHR),
        YukariEntry(vkCmdEndRenderPass2KHR),
    };

    Entry const g_SwapchainCommands[] =
    {
        YukariEntry(vkCreateSwapchainKHR),
        YukariEntry(vkDestroySwapchainKHR),
        YukariEntry(vkGetSwapchainImagesKHR),
        YukariEntry(vkAcquireNextImageKHR),
        YukariEntry(vkAcquireNextImage2KHR),
        YukariEntry(vkGetDeviceGroupPresentCapabilitiesKHR),
        YukariEntry(vkGetDeviceGroupSurfacePresentModesKHR),
        YukariEntry(vkQueuePresentKHR),
    };

    // The loader uses the same slot for its trampoline and public GDPA.
    // Only opt in for clients which call an unenabled fill-mode command.
    // This does not advertise extended dynamic state 3 or fillModeNonSolid.
    Entry const g_GuardedCommands[] =
    {
        YukariEntry(vkCmdSetPolygonModeEXT),
    };

    Entry const g_DeviceCommands[] =
    {
        YukariEntry(vkGetDeviceProcAddr),
        YukariEntry(vkDestroyDevice),
        YukariEntry(vkGetDeviceQueue),
        YukariEntry(vkDeviceWaitIdle),
        YukariEntry(vkQueueWaitIdle),
        YukariEntry(vkAllocateMemory),
        YukariEntry(vkFreeMemory),
        YukariEntry(vkMapMemory),
        YukariEntry(vkUnmapMemory),
        YukariEntry(vkFlushMappedMemoryRanges),
        YukariEntry(vkInvalidateMappedMemoryRanges),
        YukariEntry(vkGetDeviceMemoryCommitment),
        YukariEntry(vkCreateBuffer),
        YukariEntry(vkDestroyBuffer),
        YukariEntry(vkGetBufferMemoryRequirements),
        YukariEntry(vkBindBufferMemory),
        YukariEntry(vkCreateBufferView),
        YukariEntry(vkDestroyBufferView),
        YukariEntry(vkCreateImage),
        YukariEntry(vkDestroyImage),
        YukariEntry(vkGetImageMemoryRequirements),
        YukariEntry(vkGetImageSparseMemoryRequirements),
        YukariEntry(vkBindImageMemory),
        YukariEntry(vkGetImageSubresourceLayout),
        YukariEntry(vkCmdCopyImage),
        YukariEntry(vkCmdBlitImage),
        YukariEntry(vkCmdResolveImage),
        YukariEntry(vkCreateImageView),
        YukariEntry(vkDestroyImageView),
        YukariEntry(vkCreateSampler),
        YukariEntry(vkDestroySampler),
        YukariEntry(vkCreateDescriptorSetLayout),
        YukariEntry(vkDestroyDescriptorSetLayout),
        YukariEntry(vkCreateDescriptorPool),
        YukariEntry(vkDestroyDescriptorPool),
        YukariEntry(vkResetDescriptorPool),
        YukariEntry(vkAllocateDescriptorSets),
        YukariEntry(vkFreeDescriptorSets),
        YukariEntry(vkUpdateDescriptorSets),
        YukariEntry(vkCreateRenderPass),
        YukariEntry(vkDestroyRenderPass),
        YukariEntry(vkGetRenderAreaGranularity),
        YukariEntry(vkCreateFramebuffer),
        YukariEntry(vkDestroyFramebuffer),
        YukariEntry(vkCreatePipelineCache),
        YukariEntry(vkDestroyPipelineCache),
        YukariEntry(vkGetPipelineCacheData),
        YukariEntry(vkMergePipelineCaches),
        YukariEntry(vkCreateGraphicsPipelines),
        YukariEntry(vkCreateShaderModule),
        YukariEntry(vkDestroyShaderModule),
        YukariEntry(vkCreatePipelineLayout),
        YukariEntry(vkDestroyPipelineLayout),
        YukariEntry(vkCreateComputePipelines),
        YukariEntry(vkDestroyPipeline),
        YukariEntry(vkCreateCommandPool),
        YukariEntry(vkDestroyCommandPool),
        YukariEntry(vkResetCommandPool),
        YukariEntry(vkAllocateCommandBuffers),
        YukariEntry(vkFreeCommandBuffers),
        YukariEntry(vkBeginCommandBuffer),
        YukariEntry(vkEndCommandBuffer),
        YukariEntry(vkResetCommandBuffer),
        YukariEntry(vkCmdBindPipeline),
        YukariEntry(vkCmdBindDescriptorSets),
        YukariEntry(vkCmdBindVertexBuffers),
        YukariEntry(vkCmdBindIndexBuffer),
        YukariEntry(vkCmdPushConstants),
        YukariEntry(vkCmdSetViewport),
        YukariEntry(vkCmdSetScissor),
        YukariEntry(vkCmdSetLineWidth),
        YukariEntry(vkCmdSetDepthBias),
        YukariEntry(vkCmdSetBlendConstants),
        YukariEntry(vkCmdSetDepthBounds),
        YukariEntry(vkCmdSetStencilCompareMask),
        YukariEntry(vkCmdSetStencilWriteMask),
        YukariEntry(vkCmdSetStencilReference),
        YukariEntry(vkCmdClearColorImage),
        YukariEntry(vkCmdClearAttachments),
        YukariEntry(vkCmdClearDepthStencilImage),
        YukariEntry(vkCmdBeginRenderPass),
        YukariEntry(vkCmdNextSubpass),
        YukariEntry(vkCmdEndRenderPass),
        YukariEntry(vkCmdDraw),
        YukariEntry(vkCmdDrawIndexed),
        YukariEntry(vkCmdDrawIndirect),
        YukariEntry(vkCmdDrawIndexedIndirect),
        YukariEntry(vkCmdCopyBufferToImage),
        YukariEntry(vkCmdCopyImageToBuffer),
        YukariEntry(vkCmdDispatch),
        YukariEntry(vkCmdDispatchIndirect),
        YukariEntry(vkCmdCopyBuffer),
        YukariEntry(vkCmdFillBuffer),
        YukariEntry(vkCmdUpdateBuffer),
        YukariEntry(vkCmdPipelineBarrier),
        YukariEntry(vkCreateSemaphore),
        YukariEntry(vkDestroySemaphore),
        YukariEntry(vkCreateEvent),
        YukariEntry(vkDestroyEvent),
        YukariEntry(vkCreateQueryPool),
        YukariEntry(vkDestroyQueryPool),
        YukariEntry(vkGetQueryPoolResults),
        YukariEntry(vkCmdResetQueryPool),
        YukariEntry(vkCmdBeginQuery),
        YukariEntry(vkCmdEndQuery),
        YukariEntry(vkCmdWriteTimestamp),
        YukariEntry(vkCmdCopyQueryPoolResults),
        YukariEntry(vkCmdExecuteCommands),
        YukariEntry(vkCmdWaitEvents),
        YukariEntry(vkGetEventStatus),
        YukariEntry(vkSetEvent),
        YukariEntry(vkResetEvent),
        YukariEntry(vkCmdSetEvent),
        YukariEntry(vkCmdResetEvent),
        YukariEntry(vkCreateFence),
        YukariEntry(vkDestroyFence),
        YukariEntry(vkGetFenceStatus),
        YukariEntry(vkResetFences),
        YukariEntry(vkWaitForFences),
        YukariEntry(vkQueueSubmit),
        YukariEntry(vkQueueBindSparse),
        YukariEntry(vkBindBufferMemory2),
        YukariEntry(vkBindImageMemory2),
        YukariEntry(vkGetBufferMemoryRequirements2),
        YukariEntry(vkGetImageMemoryRequirements2),
        YukariEntry(vkGetImageSparseMemoryRequirements2),
        YukariEntry(vkGetDeviceQueue2),
        YukariEntry(vkGetDeviceGroupPeerMemoryFeatures),
        YukariEntry(vkCmdSetDeviceMask),
        YukariEntry(vkCmdDispatchBase),
        YukariEntry(vkTrimCommandPool),
        YukariEntry(vkGetDescriptorSetLayoutSupport),
        YukariEntry(vkCreateDescriptorUpdateTemplate),
        YukariEntry(vkDestroyDescriptorUpdateTemplate),
        YukariEntry(vkUpdateDescriptorSetWithTemplate),
        YukariEntry(vkCreateSamplerYcbcrConversion),
        YukariEntry(vkDestroySamplerYcbcrConversion),
    };

    Entry const g_Vulkan12Commands[] =
    {
        YukariPromoted(vkCreateRenderPass2),
        YukariPromoted(vkCmdBeginRenderPass2),
        YukariPromoted(vkCmdNextSubpass2),
        YukariPromoted(vkCmdEndRenderPass2),
        YukariPromoted(vkCmdDrawIndirectCount),
        YukariPromoted(vkCmdDrawIndexedIndirectCount),
        { "vkResetQueryPool", reinterpret_cast<PFN_vkVoidFunction>(
            ::vkResetQueryPoolEXT) },
        YukariPromoted(vkGetSemaphoreCounterValue),
        YukariPromoted(vkWaitSemaphores),
        YukariPromoted(vkSignalSemaphore),
        YukariEntry(vkGetBufferDeviceAddress),
        YukariEntry(vkGetBufferOpaqueCaptureAddress),
        YukariEntry(vkGetDeviceMemoryOpaqueCaptureAddress),
    };

#undef YukariPromoted
#undef YukariEntry

    PFN_vkVoidFunction LookupCoreDeviceCommand(char const* Name)
    {
        auto Address = ::Lookup(g_DeviceCommands, Name);
        if (!Address && Yukari::ApiVersion >= VK_API_VERSION_1_2)
        {
            Address = ::Lookup(g_Vulkan12Commands, Name);
        }
        return Address;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vk_icdNegotiateLoaderICDInterfaceVersion(
    uint32_t* pVersion)
{
    if (!pVersion || *pVersion < 5)
    {
        return VK_ERROR_INCOMPATIBLE_DRIVER;
    }
    *pVersion = 5;
    return VK_SUCCESS;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(
    VkInstance instance,
    char const* pName)
{
    if (!instance || !pName)
    {
        return nullptr;
    }
    PFN_vkVoidFunction Address = ::Lookup(g_PhysicalDeviceCommands, pName);
    if (!Address && instance->Properties2)
    {
        Address = ::Lookup(g_Properties2Commands, pName);
    }
    if (!Address && instance->Surface)
    {
        Address = ::Lookup(g_SurfaceCommands, pName);
    }
    if (!Address && instance->Win32)
    {
        Address = ::Lookup(g_Win32Commands, pName);
    }
    return Address;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(
    VkDevice device,
    char const* pName)
{
    if (!device || !pName)
    {
        return nullptr;
    }
    auto Address = ::LookupCoreDeviceCommand(pName);
    if (!Address && device->HostResetExtension)
    {
        Address = ::Lookup(g_HostResetCommands, pName);
    }
    if (!Address && device->TimelineExtension)
    {
        Address = ::Lookup(g_TimelineCommands, pName);
    }
    if (!Address && device->DrawCountExtension)
    {
        Address = ::Lookup(g_DrawCountCommands, pName);
    }
    if (!Address && device->RenderPass2)
    {
        Address = ::Lookup(g_RenderPass2Commands, pName);
    }
    if (!Address && device->Native.Options.GuardPolygonMode)
    {
        Address = ::Lookup(g_GuardedCommands, pName);
    }
    return Address || !device->Swapchain ? Address :
        ::Lookup(g_SwapchainCommands, pName);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(
    VkInstance instance,
    char const* pName)
{
    if (!pName)
    {
        return nullptr;
    }
    if (!instance)
    {
        return ::Lookup(g_GlobalCommands, pName);
    }
    PFN_vkVoidFunction Address = ::Lookup(g_InstanceCommands, pName);
    if (!Address && instance->DeviceGroups)
    {
        Address = ::Lookup(g_DeviceGroupCommands, pName);
    }
    if (!Address)
    {
        Address = ::vk_icdGetPhysicalDeviceProcAddr(instance, pName);
    }
    if (!Address && instance->Win32)
    {
        Address = ::Lookup(g_CreateSurfaceCommands, pName);
    }
    if (!Address && instance->Surface)
    {
        Address = ::Lookup(g_DestroySurfaceCommands, pName);
    }
    if (!Address)
    {
        Address = ::Lookup(g_HostResetCommands, pName);
    }
    if (!Address)
    {
        Address = ::Lookup(g_TimelineCommands, pName);
    }
    if (!Address)
    {
        Address = ::Lookup(g_DrawCountCommands, pName);
    }
    if (!Address)
    {
        Address = ::Lookup(g_RenderPass2Commands, pName);
    }
    if (!Address)
    {
        Address = ::Lookup(g_SwapchainCommands, pName);
    }
    return Address ? Address : ::LookupCoreDeviceCommand(pName);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(
    VkInstance instance,
    char const* pName)
{
    return ::vkGetInstanceProcAddr(instance, pName);
}
