/*
 * PROJECT:    Yukari
 * FILE:       Sync.cpp
 * PURPOSE:    Binary semaphores and host-visible events
 *
 * LICENSE:    The MIT License
 */

#include "YukariCore.h"

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSemaphore(
    VkDevice device,
    VkSemaphoreCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkSemaphore* pSemaphore)
{
    *pSemaphore = VK_NULL_HANDLE;
    if (device->Lost)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    if (pCreateInfo->flags)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    for (auto Next = static_cast<VkBaseInStructure const*>(pCreateInfo->pNext);
        Next; Next = Next->pNext)
    {
        if (Next->sType == VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO &&
            reinterpret_cast<VkSemaphoreTypeCreateInfo const*>(Next)->
                semaphoreType != VK_SEMAPHORE_TYPE_BINARY)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
    }
    auto Semaphore = Yukari::Allocate<VkSemaphore_T>(pAllocator);
    *pSemaphore = Yukari::ToHandle<VkSemaphore>(Semaphore);
    return Semaphore ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySemaphore(
    VkDevice device,
    VkSemaphore semaphore,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(Yukari::FromHandle<VkSemaphore_T>(semaphore), pAllocator);
}

// No sparse queue family or sparse resource support is advertised. Never
// accept a memory bind. Empty batches still respect binary waits and fences.
VKAPI_ATTR VkResult VKAPI_CALL vkQueueBindSparse(
    VkQueue queue,
    uint32_t bindInfoCount,
    VkBindSparseInfo const* pBindInfo,
    VkFence fence)
{
    std::unique_ptr<VkSubmitInfo[]> Submits;
    if (bindInfoCount)
    {
        Submits.reset(new (std::nothrow) VkSubmitInfo[bindInfoCount]{});
        if (!Submits)
        {
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    }
    for (uint32_t I = 0; I < bindInfoCount; ++I)
    {
        auto const& Bind = pBindInfo[I];
        if (Bind.bufferBindCount || Bind.imageOpaqueBindCount ||
            Bind.imageBindCount)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        Submits[I].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        Submits[I].pWaitSemaphores = Bind.pWaitSemaphores;
        Submits[I].waitSemaphoreCount = Bind.waitSemaphoreCount;
        Submits[I].pSignalSemaphores = Bind.pSignalSemaphores;
        Submits[I].signalSemaphoreCount = Bind.signalSemaphoreCount;
    }
    return ::vkQueueSubmit(queue, bindInfoCount, Submits.get(), fence);
}

// A binary wait needs a previously submitted signal. Both queues execute
// under the device submission lock; acquisition signals synchronously.
VkResult Yukari::ConsumeSemaphores(
    uint32_t Count,
    VkSemaphore const* Semaphores)
{
    for (uint32_t Index = 0; Index < Count; ++Index)
    {
        auto Semaphore = FromHandle<VkSemaphore_T>(Semaphores[Index]);
        if (!Semaphore || !Semaphore->Signaled.exchange(false))
        {
            Trace("Unmatched binary semaphore wait");
            return VK_ERROR_DEVICE_LOST;
        }
    }
    return VK_SUCCESS;
}

VkResult Yukari::SignalSemaphore(VkSemaphore Semaphore)
{
    auto Object = FromHandle<VkSemaphore_T>(Semaphore);
    if (!Object || Object->Signaled.exchange(true))
    {
        Trace("Invalid binary semaphore signal");
        return VK_ERROR_DEVICE_LOST;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateEvent(
    VkDevice device,
    VkEventCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkEvent* pEvent)
{
    *pEvent = VK_NULL_HANDLE;
    if (device->Lost)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    if (pCreateInfo->flags)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    auto Event = Yukari::Allocate<VkEvent_T>(pAllocator);
    *pEvent = Yukari::ToHandle<VkEvent>(Event);
    return Event ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyEvent(
    VkDevice device,
    VkEvent event,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(Yukari::FromHandle<VkEvent_T>(event), pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetEventStatus(
    VkDevice device,
    VkEvent event)
{
    if (device->Lost)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    return Yukari::FromHandle<VkEvent_T>(event)->Set ?
        VK_EVENT_SET : VK_EVENT_RESET;
}

VKAPI_ATTR VkResult VKAPI_CALL vkSetEvent(
    VkDevice device,
    VkEvent event)
{
    if (device->Lost)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    Yukari::Submission Lock(&device->Queues[0]);
    if (device->Lost)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    Yukari::FromHandle<VkEvent_T>(event)->Set = true;
    return Yukari::Resume(device);
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetEvent(
    VkDevice device,
    VkEvent event)
{
    if (device->Lost)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    Yukari::FromHandle<VkEvent_T>(event)->Set = false;
    return VK_SUCCESS;
}
