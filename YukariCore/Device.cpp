/*
 * PROJECT:    Yukari
 * FILE:       Device.cpp
 * PURPOSE:    Logical devices and their ordered submission queues
 *
 * LICENSE:    The MIT License
 */

#include "YukariCore.h"
#include <cstring>

// Only the selected queue uses the native context until its work, staging
// reads and completion checks finish. If both priorities are waiting, the
// high class may bypass a waiting low class once, never indefinitely.
Yukari::Submission::Submission(VkQueue Queue) : Device(Queue->Device)
{
    static_assert(QueuePriorities == 2);
    auto& State = *this->Device;
    std::unique_lock<std::mutex> Lock(State.SubmissionMutex);
    auto Level = Queue->Priority;
    ++State.Waiting[Level];
    State.Available.wait(Lock, [&]()
    {
        auto First = State.YieldToLow ? 0u : 1u;
        return !State.Busy && (Level == First || !State.Waiting[First]);
    });
    --State.Waiting[Level];
    State.YieldToLow = Level && State.Waiting[0];
    State.Busy = true;
}

// Called under the submission gate, either by the departing owner of the
// immediate context or by a freeing thread while no submission owns it.
void VkDevice_T::FlushRetired()
{
    if (this->RetiredBytes >= Yukari::PartBytes)
    {
        auto Bytes = this->RetiredBytes.exchange(0);
        Yukari::FlushReleases(this->Native);
        Yukari::Trace("Native release flush bytes=%llu", Bytes);
    }
}

Yukari::Submission::~Submission()
{
    auto& State = *this->Device;
    std::lock_guard<std::mutex> Lock(State.SubmissionMutex);
    State.FlushRetired();
    State.Busy = false;
    State.Available.notify_all();
}

template<typename T>
static bool RequestsIndexing(T const& Info)
{
    return Info.shaderInputAttachmentArrayDynamicIndexing ||
        Info.shaderUniformTexelBufferArrayDynamicIndexing ||
        Info.shaderStorageTexelBufferArrayDynamicIndexing ||
        Info.shaderUniformBufferArrayNonUniformIndexing ||
        Info.shaderSampledImageArrayNonUniformIndexing ||
        Info.shaderStorageBufferArrayNonUniformIndexing ||
        Info.shaderStorageImageArrayNonUniformIndexing ||
        Info.shaderInputAttachmentArrayNonUniformIndexing ||
        Info.shaderUniformTexelBufferArrayNonUniformIndexing ||
        Info.shaderStorageTexelBufferArrayNonUniformIndexing ||
        Info.descriptorBindingUniformBufferUpdateAfterBind ||
        Info.descriptorBindingSampledImageUpdateAfterBind ||
        Info.descriptorBindingStorageImageUpdateAfterBind ||
        Info.descriptorBindingStorageBufferUpdateAfterBind ||
        Info.descriptorBindingUniformTexelBufferUpdateAfterBind ||
        Info.descriptorBindingStorageTexelBufferUpdateAfterBind ||
        Info.descriptorBindingUpdateUnusedWhilePending ||
        Info.descriptorBindingPartiallyBound ||
        Info.descriptorBindingVariableDescriptorCount ||
        Info.runtimeDescriptorArray;
}

static bool UnsupportedFeatures(VkBaseInStructure const* Next)
{
    switch (Next->sType)
    {
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES:
    {
        using Features = VkPhysicalDeviceVulkan11Features;
        auto const& Info = *reinterpret_cast<Features const*>(Next);
        return Info.uniformAndStorageBuffer16BitAccess ||
            Info.storagePushConstant16 ||
            Info.storageInputOutput16 ||
            Info.multiviewGeometryShader ||
            Info.multiviewTessellationShader ||
            Info.variablePointersStorageBuffer ||
            Info.variablePointers ||
            Info.protectedMemory ||
            Info.samplerYcbcrConversion ||
            Info.shaderDrawParameters;
    }
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES:
    {
        using Features = VkPhysicalDeviceVulkan12Features;
        auto const& Info = *reinterpret_cast<Features const*>(Next);
        return Info.storageBuffer8BitAccess ||
            Info.uniformAndStorageBuffer8BitAccess ||
            Info.storagePushConstant8 ||
            Info.shaderBufferInt64Atomics ||
            Info.shaderSharedInt64Atomics ||
            Info.shaderFloat16 ||
            Info.shaderInt8 ||
            Info.descriptorIndexing ||
            ::RequestsIndexing(Info) ||
            Info.samplerFilterMinmax ||
            Info.scalarBlockLayout ||
            Info.bufferDeviceAddress ||
            Info.bufferDeviceAddressCaptureReplay ||
            Info.bufferDeviceAddressMultiDevice ||
            Info.vulkanMemoryModel ||
            Info.vulkanMemoryModelDeviceScope ||
            Info.vulkanMemoryModelAvailabilityVisibilityChains ||
            Info.shaderOutputViewportIndex ||
            Info.shaderOutputLayer;
    }
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES:
    {
        using Features = VkPhysicalDevice8BitStorageFeatures;
        auto Info = reinterpret_cast<Features const*>(Next);
        return Info->storageBuffer8BitAccess ||
            Info->uniformAndStorageBuffer8BitAccess ||
            Info->storagePushConstant8;
    }
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES:
    {
        using Features = VkPhysicalDeviceShaderAtomicInt64Features;
        auto Info = reinterpret_cast<Features const*>(Next);
        return Info->shaderBufferInt64Atomics || Info->shaderSharedInt64Atomics;
    }
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES:
    {
        using Features = VkPhysicalDeviceShaderFloat16Int8Features;
        auto Info = reinterpret_cast<Features const*>(Next);
        return Info->shaderFloat16 || Info->shaderInt8;
    }
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES:
    {
        using Features = VkPhysicalDeviceDescriptorIndexingFeatures;
        return ::RequestsIndexing(*reinterpret_cast<Features const*>(Next));
    }
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES:
    {
        using Features = VkPhysicalDeviceScalarBlockLayoutFeatures;
        return reinterpret_cast<Features const*>(Next)->scalarBlockLayout != 0;
    }
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES:
    {
        using Features = VkPhysicalDeviceBufferDeviceAddressFeatures;
        auto Info = reinterpret_cast<Features const*>(Next);
        return Info->bufferDeviceAddress ||
            Info->bufferDeviceAddressCaptureReplay ||
            Info->bufferDeviceAddressMultiDevice;
    }
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES:
    {
        using Features = VkPhysicalDeviceVulkanMemoryModelFeatures;
        auto Info = reinterpret_cast<Features const*>(Next);
        return Info->vulkanMemoryModel ||
            Info->vulkanMemoryModelDeviceScope ||
            Info->vulkanMemoryModelAvailabilityVisibilityChains;
    }
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES:
    {
        using Features = VkPhysicalDevice16BitStorageFeatures;
        auto Info = reinterpret_cast<Features const*>(Next);
        return Info->uniformAndStorageBuffer16BitAccess ||
            Info->storagePushConstant16 || Info->storageInputOutput16;
    }
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES:
    {
        auto Info = reinterpret_cast<VkPhysicalDeviceMultiviewFeatures const*>(
            Next);
        return Info->multiviewGeometryShader ||
            Info->multiviewTessellationShader;
    }
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES:
    {
        using Features = VkPhysicalDeviceVariablePointersFeatures;
        auto Info = reinterpret_cast<Features const*>(Next);
        return Info->variablePointers || Info->variablePointersStorageBuffer;
    }
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES:
        return reinterpret_cast<VkPhysicalDeviceProtectedMemoryFeatures const*>(
            Next)->protectedMemory != VK_FALSE;
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES:
        return reinterpret_cast<
            VkPhysicalDeviceSamplerYcbcrConversionFeatures const*>(
                Next)->samplerYcbcrConversion != VK_FALSE;
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES:
        return reinterpret_cast<
            VkPhysicalDeviceShaderDrawParametersFeatures const*>(
                Next)->shaderDrawParameters != VK_FALSE;
    default:
        return false;
    }
}

// A promoted feature structure can carry several requests, including
// dependencies. Record the actual fields in declaration order, not just
// the first unsupported one. Do not count the structure's tail padding.
static void TraceUnsupportedFeatures(VkBaseInStructure const* Next)
{
    bool Core11 = Next->sType ==
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    if (!Core11 && Next->sType !=
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)
    {
        Yukari::Trace("Unsupported feature structure %u", Next->sType);
        return;
    }
    using Features11 = VkPhysicalDeviceVulkan11Features;
    using Features12 = VkPhysicalDeviceVulkan12Features;
    constexpr uint32_t Fields11 = 12;
    constexpr uint32_t Fields12 = 47;
    constexpr auto First = offsetof(Features11, storageBuffer16BitAccess);
    static_assert(First == offsetof(Features12, samplerMirrorClampToEdge));
    static_assert(offsetof(Features11, shaderDrawParameters) ==
        First + (Fields11 - 1) * sizeof(VkBool32));
    static_assert(offsetof(Features12, subgroupBroadcastDynamicId) ==
        First + (Fields12 - 1) * sizeof(VkBool32));
    static_assert(Fields11 <= 64 && Fields12 <= 64);
    auto Data = reinterpret_cast<uint8_t const*>(Next) + First;
    uint64_t Mask = 0;
    auto Count = Core11 ? Fields11 : Fields12;
    for (uint32_t I = 0; I < Count; ++I)
    {
        VkBool32 Enabled;
        ::memcpy(&Enabled, Data + I * sizeof(Enabled), sizeof(Enabled));
        if (Enabled)
        {
            Mask |= uint64_t(1) << I;
        }
    }
    Yukari::Trace(
        "Unsupported feature structure %u mask=0x%llX",
        Next->sType,
        Mask);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDevice(
    VkPhysicalDevice physicalDevice,
    VkDeviceCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkDevice* pDevice)
{
    *pDevice = VK_NULL_HANDLE;
    bool Swapchain = false;
    bool Multiview = false;
    bool Storage16 = false;
    bool RenderPass2 = false;
    bool Imageless = false;
    bool SeparateLayouts = false;
    bool DrawCountExtension = false;
    bool TimelineExtension = false;
    bool TimelineSemaphore = false;
    bool SubgroupTypesExtension = false;
    bool SubgroupTypes = false;
    bool ControlExtension = false;
    bool CacheControl = false;
    bool MirrorClamp = false;
    bool HostResetExtension = false;
    bool HostQueryReset = false;
    for (uint32_t N = 0; N < pCreateInfo->enabledExtensionCount; ++N)
    {
        auto Name = pCreateInfo->ppEnabledExtensionNames[N];
        if (!::strcmp(Name, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
        {
            Swapchain = true;
        }
        else if (!::strcmp(Name, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME))
        {
            RenderPass2 = true;
        }
        else if (!::strcmp(Name, VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME))
        {
            DrawCountExtension = true;
        }
        else if (!::strcmp(Name, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME))
        {
            TimelineExtension = true;
        }
        else if (!::strcmp(
            Name,
            VK_KHR_SHADER_SUBGROUP_EXTENDED_TYPES_EXTENSION_NAME))
        {
            SubgroupTypesExtension = true;
        }
        else if (!::strcmp(Name, VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME) ||
            !::strcmp(Name, VK_KHR_MULTIVIEW_EXTENSION_NAME) ||
            !::strcmp(Name, VK_KHR_16BIT_STORAGE_EXTENSION_NAME))
        {
            // These extensions add no device commands.
            continue;
        }
        else if (!::strcmp(Name,
            VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME))
        {
            MirrorClamp = true;
        }
        else if (!::strcmp(Name, VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME))
        {
            HostResetExtension = true;
        }
        else if (!::strcmp(Name,
            VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME))
        {
            ControlExtension = true;
        }
        else
        {
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        }
    }
    if (pCreateInfo->flags || pCreateInfo->queueCreateInfoCount != 1)
    {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    VkDeviceQueueCreateInfo const& Queue = pCreateInfo->pQueueCreateInfos[0];
    if (Queue.flags || Queue.queueFamilyIndex || !Queue.queueCount ||
        Queue.queueCount > Yukari::MaxQueues || !Queue.pQueuePriorities)
    {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    constexpr auto LayoutFeatures =
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES;
    constexpr auto SubgroupFeatures =
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_EXTENDED_TYPES_FEATURES;
    bool DrawIndirectCount = DrawCountExtension;
    bool AggregateFeatures = false;
    VkPhysicalDeviceFeatures const* Requested = pCreateInfo->pEnabledFeatures;
    for (auto Next = static_cast<VkBaseInStructure const*>(pCreateInfo->pNext);
        Next; Next = Next->pNext)
    {
        if (::UnsupportedFeatures(Next))
        {
            ::TraceUnsupportedFeatures(Next);
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        if (Next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2)
        {
            Requested = &reinterpret_cast<VkPhysicalDeviceFeatures2 const*>(
                Next)->features;
        }
        else if (Next->sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES)
        {
            AggregateFeatures = true;
            using Features = VkPhysicalDeviceVulkan11Features;
            auto Info = reinterpret_cast<Features const*>(Next);
            Multiview = Info->multiview != 0;
            Storage16 = Info->storageBuffer16BitAccess != 0;
        }
        else if (Next->sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES)
        {
            using Features = VkPhysicalDevice16BitStorageFeatures;
            auto Info = reinterpret_cast<Features const*>(Next);
            Storage16 = Info->storageBuffer16BitAccess != 0;
        }
        else if (Next->sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)
        {
            AggregateFeatures = true;
            using Features = VkPhysicalDeviceVulkan12Features;
            auto Info = reinterpret_cast<Features const*>(Next);
            bool Clamp = Info->samplerMirrorClampToEdge != VK_FALSE;
            bool Count = Info->drawIndirectCount != VK_FALSE;
            if ((DrawCountExtension && !Count) || (MirrorClamp && !Clamp))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (Yukari::ApiVersion < VK_API_VERSION_1_2 &&
                (Count != DrawCountExtension || Clamp != MirrorClamp))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            MirrorClamp = Clamp;
            DrawIndirectCount = Count;
            Imageless = Info->imagelessFramebuffer != VK_FALSE;
            SeparateLayouts = Info->separateDepthStencilLayouts != VK_FALSE;
            HostQueryReset = Info->hostQueryReset != VK_FALSE;
            TimelineSemaphore = Info->timelineSemaphore != VK_FALSE;
            SubgroupTypes = Info->shaderSubgroupExtendedTypes != VK_FALSE;
        }
        else if (Next->sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES)
        {
            using Features = VkPhysicalDeviceImagelessFramebufferFeatures;
            auto Info = reinterpret_cast<Features const*>(Next);
            Imageless = Info->imagelessFramebuffer != VK_FALSE;
        }
        else if (Next->sType == LayoutFeatures)
        {
            using Features =
                VkPhysicalDeviceSeparateDepthStencilLayoutsFeatures;
            auto Info = reinterpret_cast<Features const*>(Next);
            SeparateLayouts = Info->separateDepthStencilLayouts != VK_FALSE;
        }
        else if (Next->sType == SubgroupFeatures)
        {
            using Features =
                VkPhysicalDeviceShaderSubgroupExtendedTypesFeatures;
            auto Info = reinterpret_cast<Features const*>(Next);
            SubgroupTypes = Info->shaderSubgroupExtendedTypes != VK_FALSE;
        }
        else if (Next->sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES)
        {
            using Features = VkPhysicalDeviceTimelineSemaphoreFeatures;
            auto Info = reinterpret_cast<Features const*>(Next);
            TimelineSemaphore = Info->timelineSemaphore != VK_FALSE;
        }
        else if (Next->sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES)
        {
            using Features = VkPhysicalDeviceMultiviewFeatures;
            Multiview = reinterpret_cast<Features const*>(Next)->multiview != 0;
        }
        else if (Next->sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES)
        {
            using Reset = VkPhysicalDeviceHostQueryResetFeatures;
            HostQueryReset = reinterpret_cast<Reset const*>(Next)->
                hostQueryReset != VK_FALSE;
        }
        else if (ControlExtension && Next->sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES)
        {
            using Control = VkPhysicalDevicePipelineCreationCacheControlFeatures;
            auto Features = reinterpret_cast<Control const*>(Next);
            CacheControl = Features->pipelineCreationCacheControl != 0;
        }
        else if (Next->sType ==
            VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO)
        {
            auto Group = reinterpret_cast<VkDeviceGroupDeviceCreateInfo const*>(
                Next);
            if (Group->physicalDeviceCount > 1 ||
                (Group->physicalDeviceCount &&
                    Group->pPhysicalDevices[0] != physicalDevice))
            {
                return VK_ERROR_INITIALIZATION_FAILED;
            }
        }
    }
    if (Yukari::ApiVersion < VK_API_VERSION_1_2 &&
        ((HostQueryReset && !HostResetExtension) ||
            (TimelineSemaphore && !TimelineExtension) ||
            (SubgroupTypes && !SubgroupTypesExtension)))
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    VkPhysicalDeviceFeatures Enabled = {};
    if (Requested && physicalDevice->Options.ShaderModel() >= 41)
    {
        Enabled.independentBlend = Requested->independentBlend;
        Enabled.imageCubeArray = Requested->imageCubeArray;
    }
    if (Requested && Requested->robustBufferAccess)
    {
        Enabled.robustBufferAccess = VK_TRUE;
    }
    if (Requested && Requested->depthBiasClamp)
    {
        Enabled.depthBiasClamp = VK_TRUE;
    }
    if (Requested && Requested->shaderInt16)
    {
        Enabled.shaderInt16 = VK_TRUE;
    }
    if (Requested && Requested->textureCompressionETC2)
    {
        Enabled.textureCompressionETC2 = VK_TRUE;
    }
    if (Requested && ::memcmp(Requested, &Enabled, sizeof(Enabled)))
    {
        Yukari::Trace("vkCreateDevice rejected unsupported feature");
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }

    VkDevice Device = Yukari::Allocate<VkDevice_T>(
        pAllocator,
        VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
    if (!Device)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    ::set_loader_magic_value(Device);
    Device->QueueCount = Queue.queueCount;
    for (uint32_t N = 0; N < Device->QueueCount; ++N)
    {
        auto& Handle = Device->Queues[N];
        ::set_loader_magic_value(&Handle);
        Handle.Device = Device;
        Handle.Index = N;
        Handle.Priority = Queue.pQueuePriorities[N] >= 0.5f ? 1u : 0u;
        Yukari::Trace("Queue create index=%u priority=%u", N,
            Handle.Priority);
    }
    Device->PhysicalDevice = physicalDevice;
    Device->Swapchain = Swapchain;
    Device->MirrorClamp = MirrorClamp;
    Device->Multiview = Multiview;
    Device->Storage16 = Storage16;
    Device->RenderPass2 = RenderPass2;
    Device->ImagelessFramebuffer = Imageless;
    Device->SeparateDepthStencilLayouts = SeparateLayouts;
    Device->DrawCountExtension = DrawCountExtension;
    Device->DrawIndirectCount = DrawIndirectCount;
    Device->TimelineExtension = TimelineExtension;
    Device->TimelineSemaphore = TimelineSemaphore;
    Device->HostResetExtension = HostResetExtension;
    Device->HostQueryReset = HostQueryReset;
    Device->CacheControl = CacheControl;
    Device->Robust = Enabled.robustBufferAccess != VK_FALSE;
    Device->IndependentBlend = Enabled.independentBlend != VK_FALSE;
    Device->CubeArrays = Enabled.imageCubeArray != VK_FALSE;
    VkResult Result = Yukari::OpenAdapter(physicalDevice, Device->Native);
    if (Result != VK_SUCCESS || Device->Native.Bgra != physicalDevice->Bgra ||
        Device->Native.Compute != physicalDevice->Compute)
    {
        Yukari::Free(Device, pAllocator);
        return Result != VK_SUCCESS ? Result : VK_ERROR_INITIALIZATION_FAILED;
    }
    // Both aggregate feature structures first appeared in 1.2. Clients
    // using them beyond their declared API may also call the loader's
    // fill trampoline without enabling the extension. Limit the guard to
    // that invalid device request, not other devices on the same instance.
    auto& Options = Device->Native.Options;
    if (Options.AutomaticPolygonGuard && AggregateFeatures &&
        physicalDevice->RequestedApi < VK_API_VERSION_1_2)
    {
        Options.GuardPolygonMode = true;
        Yukari::Trace("Out-of-version feature chain api=%u fill guard=1",
            physicalDevice->RequestedApi);
    }
    Result = Yukari::CreateBuffer(
        Device->Native,
        Yukari::TransferBytes,
        false,
        Device->Native.Scratch);
    if (Result == VK_SUCCESS)
    {
        Result = Yukari::CreateBuffer(
            Device->Native,
            Yukari::TransferBytes,
            true,
            Device->Native.Staging);
    }
    if (Result != VK_SUCCESS)
    {
        Yukari::Free(Device, pAllocator);
        return Result;
    }
    Yukari::TraceModules("device");
    Yukari::Trace("Device robustBufferAccess=%u", Device->Robust ? 1u : 0u);
    Yukari::Trace("Device storageBuffer16BitAccess=%u", Storage16 ? 1u : 0u);
    Yukari::TraceIdentity(
        "vkCreateDevice queues=%u compute=%u swapchain=%u cacheControl=%u",
        Device->QueueCount,
        Device->Native.Compute != Yukari::ComputeMode::Unavailable ? 1u : 0u,
        Swapchain ? 1u : 0u, CacheControl ? 1u : 0u);
    *pDevice = Device;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDevice(
    VkDevice device,
    VkAllocationCallbacks const* pAllocator)
{
    if (device)
    {
        Yukari::DropWork(device);
        Yukari::Free(device, pAllocator);
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue(
    VkDevice device,
    uint32_t queueFamilyIndex,
    uint32_t queueIndex,
    VkQueue* pQueue)
{
    *pQueue = !queueFamilyIndex && queueIndex < device->QueueCount ?
        &device->Queues[queueIndex] : nullptr;
    Yukari::Trace("vkGetDeviceQueue family=%u index=%u valid=%u",
        queueFamilyIndex, queueIndex, *pQueue ? 1u : 0u);
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueueWaitIdle(VkQueue queue)
{
    auto Device = queue->Device;
    std::unique_lock<std::mutex> Lock(Device->SubmissionMutex);
    Device->Available.wait(Lock, [queue]()
    {
        return !queue->Pending || queue->Device->Lost;
    });
    return Device->Lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice device)
{
    std::unique_lock<std::mutex> Lock(device->SubmissionMutex);
    device->Available.wait(Lock, [device]()
    {
        if (device->Busy || device->Waiting[0] || device->Waiting[1])
        {
            return false;
        }
        for (uint32_t I = 0; I < device->QueueCount; ++I)
        {
            if (device->Queues[I].Pending && !device->Lost)
            {
                return false;
            }
        }
        return true;
    });
    return device->Lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}
