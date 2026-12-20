/*
 * PROJECT:    Yukari
 * FILE:       Fence.cpp
 * PURPOSE:    Host-visible completion of synchronous submissions
 *
 * LICENSE:    The MIT License
 */

#include "YukariCore.h"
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
