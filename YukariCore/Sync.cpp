/*
 * PROJECT:    Yukari
 * FILE:       Sync.cpp
 * PURPOSE:    Fences, semaphores and host-visible events
 *
 * LICENSE:    The MIT License
 */

#include "YukariCore.h"
#include <algorithm>
#include <chrono>

VKAPI_ATTR VkResult VKAPI_CALL vkCreateFence(
    VkDevice device,
    VkFenceCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkFence* pFence)
{
    UNREFERENCED_PARAMETER(device);
    auto Fence = Yukari::Allocate<VkFence_T>(pAllocator);
    if (!Fence)
    {
        *pFence = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Fence->Signaled = (pCreateInfo->flags & VK_FENCE_CREATE_SIGNALED_BIT) != 0;
    *pFence = Yukari::ToHandle<VkFence>(Fence);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyFence(
    VkDevice device,
    VkFence fence,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(Yukari::FromHandle<VkFence_T>(fence), pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetFences(
    VkDevice device,
    uint32_t fenceCount,
    VkFence const* pFences)
{
    if (device->Lost)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    for (uint32_t Index = 0; Index < fenceCount; ++Index)
    {
        Yukari::FromHandle<VkFence_T>(pFences[Index])->Signaled = false;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetFenceStatus(
    VkDevice device,
    VkFence fence)
{
    if (device->Lost)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    return Yukari::FromHandle<VkFence_T>(fence)->Signaled ?
        VK_SUCCESS : VK_NOT_READY;
}

VKAPI_ATTR VkResult VKAPI_CALL vkWaitForFences(
    VkDevice device,
    uint32_t fenceCount,
    VkFence const* pFences,
    VkBool32 waitAll,
    uint64_t timeout)
{
    using std::chrono::steady_clock;
    auto Start = steady_clock::now();
    for (;;)
    {
        if (device->Lost)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        uint32_t Signaled = 0;
        for (uint32_t Index = 0; Index < fenceCount; ++Index)
        {
            if (Yukari::FromHandle<VkFence_T>(pFences[Index])->Signaled)
            {
                ++Signaled;
            }
        }
        if (Signaled == fenceCount || (!waitAll && Signaled))
        {
            return VK_SUCCESS;
        }
        auto Elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
            steady_clock::now() - Start);
        if (static_cast<uint64_t>(Elapsed.count()) >= timeout)
        {
            return VK_TIMEOUT;
        }
        ::Sleep(1);
    }
}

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
    VkSemaphoreTypeCreateInfo const* Type = nullptr;
    for (auto Next = static_cast<VkBaseInStructure const*>(pCreateInfo->pNext);
        Next; Next = Next->pNext)
    {
        if (Next->sType != VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO)
        {
            continue;
        }
        Type = reinterpret_cast<VkSemaphoreTypeCreateInfo const*>(Next);
        if (Type->semaphoreType != VK_SEMAPHORE_TYPE_BINARY &&
            (Type->semaphoreType != VK_SEMAPHORE_TYPE_TIMELINE ||
                !device->TimelineSemaphore))
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        break;
    }
    auto Semaphore = Yukari::Allocate<VkSemaphore_T>(pAllocator);
    if (!Semaphore)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    if (Type && Type->semaphoreType == VK_SEMAPHORE_TYPE_TIMELINE)
    {
        Semaphore->Timeline = true;
        Semaphore->Value = Type->initialValue;
        Yukari::Trace("Timeline initial=%llu", Type->initialValue);
    }
    else if (Type)
    {
        Yukari::Trace("Binary typed");
    }
    *pSemaphore = Yukari::ToHandle<VkSemaphore>(Semaphore);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySemaphore(
    VkDevice device,
    VkSemaphore semaphore,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(Yukari::FromHandle<VkSemaphore_T>(semaphore), pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetSemaphoreCounterValueKHR(
    VkDevice device,
    VkSemaphore semaphore,
    uint64_t* pValue)
{
    auto Object = Yukari::FromHandle<VkSemaphore_T>(semaphore);
    if (device->Lost || !Object->Timeline)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    *pValue = Object->Value.load();
    Yukari::Trace("Timeline counter=%llu", *pValue);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkWaitSemaphoresKHR(
    VkDevice device,
    VkSemaphoreWaitInfo const* pWaitInfo,
    uint64_t timeout)
{
    using std::chrono::nanoseconds;
    using std::chrono::steady_clock;
    auto Start = steady_clock::now();
    if (!pWaitInfo->semaphoreCount)
    {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    bool Any = (pWaitInfo->flags & VK_SEMAPHORE_WAIT_ANY_BIT) != 0;
    std::unique_lock<std::mutex> Lock(device->SubmissionMutex);
    for (;;)
    {
        if (device->Lost)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        uint32_t Ready = 0;
        uint32_t Count = pWaitInfo->semaphoreCount;
        for (uint32_t Index = 0; Index < Count; ++Index)
        {
            auto Object = Yukari::FromHandle<VkSemaphore_T>(
                pWaitInfo->pSemaphores[Index]);
            if (!Object->Timeline)
            {
                return VK_ERROR_DEVICE_LOST;
            }
            if (Object->Value.load() >= pWaitInfo->pValues[Index])
            {
                ++Ready;
            }
        }
        bool Satisfied = Any ? Ready != 0 : Ready == Count;
        auto Elapsed = std::chrono::duration_cast<nanoseconds>(
            steady_clock::now() - Start);
        auto Used = static_cast<uint64_t>(Elapsed.count());
        if (Satisfied || Used >= timeout)
        {
            for (uint32_t Index = 0; Index < Count; ++Index)
            {
                auto Object = Yukari::FromHandle<VkSemaphore_T>(
                    pWaitInfo->pSemaphores[Index]);
                Yukari::Trace(
                    "Timeline target=%llu observed=%llu",
                    pWaitInfo->pValues[Index],
                    Object->Value.load());
            }
            Lock.unlock();
            Yukari::Trace(
                "Timeline host ready=%u count=%u any=%u timeout=%llu",
                Ready,
                Count,
                Any ? 1u : 0u,
                timeout);
            return Satisfied ? VK_SUCCESS : VK_TIMEOUT;
        }
        if (timeout == UINT64_MAX)
        {
            device->Available.wait(Lock);
        }
        else
        {
            // Do not overflow the clock deadline for large finite timeouts.
            constexpr nanoseconds Interval = std::chrono::seconds(1);
            auto Remaining = std::min<uint64_t>(
                timeout - Used,
                Interval.count());
            device->Available.wait_for(Lock, nanoseconds(Remaining));
        }
    }
}

VkResult Yukari::SignalTimeline(
    VkDevice Device,
    VkSemaphore_T& Semaphore,
    uint64_t Value)
{
    std::lock_guard<std::mutex> Lock(Device->SubmissionMutex);
    if (!Semaphore.Timeline || Value <= Semaphore.Value.load())
    {
        return VK_ERROR_DEVICE_LOST;
    }
    Semaphore.Value = Value;
    Device->Available.notify_all();
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkSignalSemaphoreKHR(
    VkDevice device,
    VkSemaphoreSignalInfo const* pSignalInfo)
{
    Yukari::Submission Lock(&device->Queues[0]);
    auto Object = Yukari::FromHandle<VkSemaphore_T>(pSignalInfo->semaphore);
    if (device->Lost)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    auto Result = Yukari::SignalTimeline(device, *Object, pSignalInfo->value);
    if (Result != VK_SUCCESS)
    {
        return Result;
    }
    Yukari::Trace("Timeline host signal=%llu", pSignalInfo->value);
    return Yukari::Resume(device);
}

// No sparse queue family or sparse resource support is advertised. Never
// accept a memory bind. Empty batches still respect waits and fences.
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
        Submits[I].pNext = Bind.pNext;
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
        if (!Semaphore || Semaphore->Timeline || !Semaphore->Value.exchange(0))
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
    if (!Object || Object->Timeline || Object->Value.exchange(1))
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
