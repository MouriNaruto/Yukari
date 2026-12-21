/*
 * PROJECT:    Yukari
 * FILE:       Surface.cpp
 * PURPOSE:    Win32 surfaces, FIFO acquisition and DXGI presentation
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include <chrono>
#include <cwchar>

struct VkSurfaceKHR_T
{
    HWND Window = nullptr;
};

struct VkSwapchainKHR_T
{
    Yukari::ComPtr<IDXGISwapChain> Chain;
    HWND Window = nullptr;
    VkExtent2D Size = {};
    DXGI_FORMAT Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    VkImage_T Images[3];
    std::atomic<bool> Acquired[3] = {};
    uint32_t Count = 0;
    uint32_t Next = 0;
    bool Retired = false;

    VkResult CheckSize() const
    {
        RECT Client = {};
        if (!::GetClientRect(this->Window, &Client))
        {
            return VK_ERROR_SURFACE_LOST_KHR;
        }
        return Client.right == static_cast<LONG>(this->Size.width) &&
            Client.bottom == static_cast<LONG>(this->Size.height) ?
            VK_SUCCESS : VK_ERROR_OUT_OF_DATE_KHR;
    }
};

namespace
{
    // The acquired image is a private texture, not a DXGI back buffer.
    // Clears and transfers populate it before Present copies its contents.
    constexpr VkImageUsageFlags g_SwapchainUsage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

    constexpr VkSurfaceFormatKHR g_Formats[] =
    {
        { VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
        { VK_FORMAT_R8G8B8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
        { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR }
    };

    // Optional diagnostic, separate from shader capture. Read at most three
    // submitted RGBA8 images per process, never the desktop or other windows.
    void CaptureFrame(VkImage_T& Image)
    {
        wchar_t Flag[2] = {};
        if (::GetEnvironmentVariableW(L"YUKARI_DEBUG", Flag, 2) != 1 ||
            Flag[0] != L'1' ||
            ::GetEnvironmentVariableW(L"YUKARI_CAPTURE_FRAMES", Flag, 2) != 1 ||
            Flag[0] != L'1')
        {
            return;
        }
        static std::atomic<uint32_t> Serial = 0;
        if (Serial >= 3)
        {
            return;
        }
        auto Index = Serial++;
        wchar_t Folder[1024] = {};
        wchar_t Path[1100] = {};
        DWORD Size = ::GetEnvironmentVariableW(L"YUKARI_TRACE_DIRECTORY",
            Folder, ARRAYSIZE(Folder));
        if (Index >= 3 || !Size || Size >= ARRAYSIZE(Folder) ||
            ::swprintf_s(Path, L"%ls\\Frame%06u.rgba", Folder, Index) < 0)
        {
            return;
        }
        DWORD Bytes = Image.Size.width * Image.Size.height * 4;
        VkDeviceMemory_T Memory;
        Memory.Host = static_cast<uint8_t*>(::VirtualAlloc(nullptr, Bytes,
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        Yukari::ImageCopy Copy;
        Copy.Image = &Image;
        Copy.Memory = &Memory;
        Copy.Read = true;
        Copy.Pitch = Image.Size.width * 4;
        Copy.Region.extent = Image.Size;
        if (!Memory.Host || Yukari::TransferPixels(Copy) != VK_SUCCESS)
        {
            Yukari::Trace("Frame readback failed index=%u", Index);
            return;
        }
        HANDLE File = ::CreateFileW(Path, GENERIC_WRITE, 0, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (File == INVALID_HANDLE_VALUE)
        {
            Yukari::Trace("Frame capture open failed: %lu", ::GetLastError());
            return;
        }
        DWORD Written = 0;
        BOOL Saved = ::WriteFile(File, Memory.Host, Bytes, &Written, nullptr);
        ::CloseHandle(File);
        Yukari::Trace("Frame capture index=%u size=%ux%u bytes=%lu complete=%u",
            Index, Image.Size.width, Image.Size.height, Written,
            Saved && Written == Bytes ? 1u : 0u);
    }

    VkResult CreateChain(
        _In_ IDXGIDevice* Device,
        VkSwapchainKHR_T& Swapchain)
    {
        Yukari::ComPtr<IDXGIAdapter> Adapter;
        Yukari::ComPtr<IDXGIFactory> Factory;
        if (FAILED(Device->GetAdapter(&Adapter)) ||
            FAILED(Adapter->GetParent(IID_PPV_ARGS(&Factory))))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        // The application images are independent textures. Copying their
        // bits to a UNORM back buffer preserves both UNORM and sRGB output.
        DXGI_SWAP_CHAIN_DESC Description = {};
        Description.BufferDesc.Width = Swapchain.Size.width;
        Description.BufferDesc.Height = Swapchain.Size.height;
        Description.BufferDesc.Format = Swapchain.Format;
        Description.SampleDesc.Count = 1;
        Description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        Description.BufferCount = 2;
        Description.OutputWindow = Swapchain.Window;
        Description.Windowed = TRUE;
        // A downlevel platform update may expose IDXGIFactory2 without
        // windowed flip support. The Vulkan images are not DXGI buffers:
        // a single discard buffer suffices for the same FIFO copy path.
        Yukari::ComPtr<IDXGIFactory2> Extended;
        HRESULT Result = Factory.As(&Extended);
        if (SUCCEEDED(Result))
        {
            Description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            Result = Factory->CreateSwapChain(Device, &Description,
                &Swapchain.Chain);
        }
        if (Result == E_NOINTERFACE || Result == DXGI_ERROR_UNSUPPORTED ||
            Result == DXGI_ERROR_INVALID_CALL || Result == E_INVALIDARG ||
            Result == E_NOTIMPL)
        {
            Description.BufferCount = 1;
            Description.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            Result = Factory->CreateSwapChain(Device, &Description,
                &Swapchain.Chain);
        }
        if (SUCCEEDED(Result))
        {
            Yukari::Trace("DXGI swap effect=%u buffers=%u",
                Description.SwapEffect, Description.BufferCount);
            Result = Factory->MakeWindowAssociation(
                Swapchain.Window,
                DXGI_MWA_NO_ALT_ENTER);
        }
        if (FAILED(Result))
        {
            Yukari::Trace("DXGI swapchain failed: 0x%08lX", Result);
            return Result == E_OUTOFMEMORY ? VK_ERROR_OUT_OF_DEVICE_MEMORY :
                VK_ERROR_INITIALIZATION_FAILED;
        }
        return VK_SUCCESS;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateWin32SurfaceKHR(
    VkInstance instance,
    VkWin32SurfaceCreateInfoKHR const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkSurfaceKHR* pSurface)
{
    *pSurface = VK_NULL_HANDLE;
    if (!instance->Surface || !instance->Win32)
    {
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    if (!::IsWindow(pCreateInfo->hwnd))
    {
        return VK_ERROR_SURFACE_LOST_KHR;
    }
    auto Surface = Yukari::Allocate<VkSurfaceKHR_T>(pAllocator);
    if (!Surface)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Surface->Window = pCreateInfo->hwnd;
    *pSurface = Yukari::ToHandle<VkSurfaceKHR>(Surface);
    Yukari::Trace("Win32 surface HWND=%p", Surface->Window);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySurfaceKHR(
    VkInstance instance,
    VkSurfaceKHR surface,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(instance);
    Yukari::Free(Yukari::FromHandle<VkSurfaceKHR_T>(surface), pAllocator);
}

VKAPI_ATTR VkBool32 VKAPI_CALL vkGetPhysicalDeviceWin32PresentationSupportKHR(
    VkPhysicalDevice physicalDevice,
    uint32_t queueFamilyIndex)
{
    UNREFERENCED_PARAMETER(physicalDevice);
    return queueFamilyIndex == 0;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceSupportKHR(
    VkPhysicalDevice physicalDevice,
    uint32_t queueFamilyIndex,
    VkSurfaceKHR surface,
    VkBool32* pSupported)
{
    *pSupported = VK_FALSE;
    if (!::IsWindow(Yukari::FromHandle<VkSurfaceKHR_T>(surface)->Window))
    {
        return VK_ERROR_SURFACE_LOST_KHR;
    }
    *pSupported = ::vkGetPhysicalDeviceWin32PresentationSupportKHR(
        physicalDevice,
        queueFamilyIndex);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
    VkPhysicalDevice physicalDevice,
    VkSurfaceKHR surface,
    VkSurfaceCapabilitiesKHR* pSurfaceCapabilities)
{
    UNREFERENCED_PARAMETER(physicalDevice);
    auto Surface = Yukari::FromHandle<VkSurfaceKHR_T>(surface);
    RECT Client = {};
    if (!::GetClientRect(Surface->Window, &Client))
    {
        return VK_ERROR_SURFACE_LOST_KHR;
    }
    VkSurfaceCapabilitiesKHR& Caps = *pSurfaceCapabilities;
    Caps = {};
    Caps.minImageCount = 2;
    Caps.maxImageCount = 3;
    Caps.currentExtent.width = static_cast<uint32_t>(Client.right);
    Caps.currentExtent.height = static_cast<uint32_t>(Client.bottom);
    Caps.minImageExtent = Caps.currentExtent;
    Caps.maxImageExtent = Caps.currentExtent;
    Caps.maxImageArrayLayers = 1;
    Caps.currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    Caps.supportedTransforms = Caps.currentTransform;
    Caps.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    Caps.supportedUsageFlags = ::g_SwapchainUsage;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceFormatsKHR(
    VkPhysicalDevice physicalDevice,
    VkSurfaceKHR surface,
    uint32_t* pSurfaceFormatCount,
    VkSurfaceFormatKHR* pSurfaceFormats)
{
    UNREFERENCED_PARAMETER(physicalDevice);
    if (!::IsWindow(Yukari::FromHandle<VkSurfaceKHR_T>(surface)->Window))
    {
        return VK_ERROR_SURFACE_LOST_KHR;
    }
    uint32_t Count = physicalDevice->Bgra ? ARRAYSIZE(::g_Formats) :
        ARRAYSIZE(::g_Formats) - 1;
    if (!pSurfaceFormats || *pSurfaceFormatCount > Count)
    {
        *pSurfaceFormatCount = Count;
    }
    if (pSurfaceFormats)
    {
        for (uint32_t Index = 0; Index < *pSurfaceFormatCount; ++Index)
        {
            pSurfaceFormats[Index] = ::g_Formats[Index];
        }
    }
    return *pSurfaceFormatCount == Count ? VK_SUCCESS : VK_INCOMPLETE;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfacePresentModesKHR(
    VkPhysicalDevice physicalDevice,
    VkSurfaceKHR surface,
    uint32_t* pPresentModeCount,
    VkPresentModeKHR* pPresentModes)
{
    UNREFERENCED_PARAMETER(physicalDevice);
    if (!::IsWindow(Yukari::FromHandle<VkSurfaceKHR_T>(surface)->Window))
    {
        return VK_ERROR_SURFACE_LOST_KHR;
    }
    if (pPresentModes)
    {
        if (!*pPresentModeCount)
        {
            return VK_INCOMPLETE;
        }
        *pPresentModes = VK_PRESENT_MODE_FIFO_KHR;
    }
    *pPresentModeCount = 1;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSwapchainKHR(
    VkDevice device,
    VkSwapchainCreateInfoKHR const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkSwapchainKHR* pSwapchain)
{
    *pSwapchain = VK_NULL_HANDLE;
    if (!device->Swapchain)
    {
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    auto Old = Yukari::FromHandle<VkSwapchainKHR_T>(pCreateInfo->oldSwapchain);
    if (Old)
    {
        Old->Retired = true;
    }
    VkExtent2D Size = pCreateInfo->imageExtent;
    if (pCreateInfo->flags || pCreateInfo->minImageCount < 2 ||
        pCreateInfo->minImageCount > 3 || !Size.width || !Size.height ||
        Size.width > Yukari::MaxExtent || Size.height > Yukari::MaxExtent ||
        (pCreateInfo->imageFormat != VK_FORMAT_R8G8B8A8_UNORM &&
            pCreateInfo->imageFormat != VK_FORMAT_R8G8B8A8_SRGB &&
            (pCreateInfo->imageFormat != VK_FORMAT_B8G8R8A8_UNORM ||
                !device->PhysicalDevice->Bgra)) ||
        pCreateInfo->imageColorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR ||
        !pCreateInfo->imageUsage ||
        (pCreateInfo->imageUsage & ~::g_SwapchainUsage) ||
        pCreateInfo->imageSharingMode != VK_SHARING_MODE_EXCLUSIVE ||
        pCreateInfo->imageArrayLayers != 1 ||
        pCreateInfo->preTransform != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR ||
        pCreateInfo->compositeAlpha != VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ||
        pCreateInfo->presentMode != VK_PRESENT_MODE_FIFO_KHR)
    {
        Yukari::Trace("Unsupported swapchain %ux%u images=%u format=%u "
            "usage=0x%X mode=%u flags=0x%X", Size.width, Size.height,
            pCreateInfo->minImageCount, pCreateInfo->imageFormat,
            pCreateInfo->imageUsage, pCreateInfo->presentMode,
            pCreateInfo->flags);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    auto Swapchain = Yukari::Allocate<VkSwapchainKHR_T>(pAllocator);
    if (!Swapchain)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Swapchain->Window = Yukari::FromHandle<VkSurfaceKHR_T>(
        pCreateInfo->surface)->Window;
    Swapchain->Size = Size;
    Swapchain->Count = pCreateInfo->minImageCount;
    if (pCreateInfo->imageFormat == VK_FORMAT_B8G8R8A8_UNORM)
    {
        Swapchain->Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    }
    VkResult Result = Swapchain->CheckSize();
    if (Result == VK_SUCCESS)
    {
        if (Old && Old->Window == Swapchain->Window)
        {
            // Flip model permits one DXGI chain per HWND. Retired Vulkan
            // images remain independent, including images still acquired.
            Swapchain->Chain = Old->Chain;
            bool Resize = Old->Size.width != Size.width ||
                Old->Size.height != Size.height ||
                Old->Format != Swapchain->Format;
            if (Resize &&
                FAILED(Swapchain->Chain->ResizeBuffers(0, Size.width,
                    Size.height, Swapchain->Format, 0)))
            {
                Result = VK_ERROR_OUT_OF_DATE_KHR;
            }
        }
        else
        {
            Result = ::CreateChain(device->Native.Device.Get(), *Swapchain);
        }
    }
    for (uint32_t Index = 0;
        Result == VK_SUCCESS && Index < Swapchain->Count; ++Index)
    {
        auto& Image = Swapchain->Images[Index];
        Image.Device = device;
        Image.Format = pCreateInfo->imageFormat;
        Image.Size = Size;
        Image.Usage = pCreateInfo->imageUsage;
        Result = Yukari::CreateTexture(Image);
    }
    if (Result != VK_SUCCESS)
    {
        Yukari::Free(Swapchain, pAllocator);
        return Result;
    }
    *pSwapchain = Yukari::ToHandle<VkSwapchainKHR>(Swapchain);
    Yukari::Trace("Swapchain image usage=0x%X", pCreateInfo->imageUsage);
    Yukari::Trace("DXGI swapchain %ux%u images=%u format=%u",
        Size.width, Size.height, Swapchain->Count, pCreateInfo->imageFormat);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySwapchainKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(Yukari::FromHandle<VkSwapchainKHR_T>(swapchain), pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetSwapchainImagesKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    uint32_t* pSwapchainImageCount,
    VkImage* pSwapchainImages)
{
    UNREFERENCED_PARAMETER(device);
    auto Chain = Yukari::FromHandle<VkSwapchainKHR_T>(swapchain);
    if (!pSwapchainImages || *pSwapchainImageCount > Chain->Count)
    {
        *pSwapchainImageCount = Chain->Count;
    }
    if (pSwapchainImages)
    {
        for (uint32_t Index = 0; Index < *pSwapchainImageCount; ++Index)
        {
            pSwapchainImages[Index] = Yukari::ToHandle<VkImage>(
                &Chain->Images[Index]);
        }
    }
    return *pSwapchainImageCount == Chain->Count ? VK_SUCCESS : VK_INCOMPLETE;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAcquireNextImageKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    uint64_t timeout,
    VkSemaphore semaphore,
    VkFence fence,
    uint32_t* pImageIndex)
{
    auto Chain = Yukari::FromHandle<VkSwapchainKHR_T>(swapchain);
    using Clock = std::chrono::steady_clock;
    auto Start = Clock::now();
    while (!device->Lost)
    {
        VkResult Result = Chain->CheckSize();
        if (Chain->Retired || Result != VK_SUCCESS)
        {
            return Chain->Retired ? VK_ERROR_OUT_OF_DATE_KHR : Result;
        }
        for (uint32_t N = 0; N < Chain->Count; ++N)
        {
            uint32_t Index = (Chain->Next + N) % Chain->Count;
            if (Chain->Acquired[Index].exchange(true))
            {
                continue;
            }
            Chain->Next = (Index + 1) % Chain->Count;
            *pImageIndex = Index;
            if (semaphore && Yukari::SignalSemaphore(semaphore) != VK_SUCCESS)
            {
                device->Lost = true;
                return VK_ERROR_DEVICE_LOST;
            }
            if (fence)
            {
                Yukari::FromHandle<VkFence_T>(fence)->Signaled = true;
            }
            Yukari::Trace("Acquire image=%u semaphore=%u fence=%u",
                Index, semaphore ? 1u : 0u, fence ? 1u : 0u);
            return VK_SUCCESS;
        }
        if (!timeout)
        {
            return VK_NOT_READY;
        }
        auto Elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now() - Start);
        if (static_cast<uint64_t>(Elapsed.count()) >= timeout)
        {
            return VK_TIMEOUT;
        }
        ::Sleep(1);
    }
    return VK_ERROR_DEVICE_LOST;
}

// Only one physical device participates in the group. It owns the whole
// client area and can present only its own image through its local chain.
VKAPI_ATTR VkResult VKAPI_CALL vkGetDeviceGroupPresentCapabilitiesKHR(
    VkDevice device,
    VkDeviceGroupPresentCapabilitiesKHR* pDeviceGroupPresentCapabilities)
{
    auto& Caps = *pDeviceGroupPresentCapabilities;
    for (auto& Mask : Caps.presentMask)
    {
        Mask = 0;
    }
    Caps.presentMask[0] = 1;
    Caps.modes = VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR;
    return device->Lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetDeviceGroupSurfacePresentModesKHR(
    VkDevice device,
    VkSurfaceKHR surface,
    VkDeviceGroupPresentModeFlagsKHR* pModes)
{
    VkSurfaceCapabilitiesKHR Caps;
    auto Result = ::vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
        device->PhysicalDevice, surface, &Caps);
    if (Result == VK_SUCCESS)
    {
        *pModes = VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR;
    }
    return Result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDevicePresentRectanglesKHR(
    VkPhysicalDevice physicalDevice,
    VkSurfaceKHR surface,
    uint32_t* pRectCount,
    VkRect2D* pRects)
{
    VkSurfaceCapabilitiesKHR Caps;
    auto Result = ::vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
        physicalDevice, surface, &Caps);
    if (Result != VK_SUCCESS)
    {
        return Result;
    }
    if (pRects)
    {
        if (!*pRectCount)
        {
            return VK_INCOMPLETE;
        }
        pRects[0] = { {}, Caps.currentExtent };
    }
    *pRectCount = 1;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAcquireNextImage2KHR(
    VkDevice device,
    VkAcquireNextImageInfoKHR const* pAcquireInfo,
    uint32_t* pImageIndex)
{
    auto const& Info = *pAcquireInfo;
    if (Info.deviceMask != 1)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    return ::vkAcquireNextImageKHR(device, Info.swapchain, Info.timeout,
        Info.semaphore, Info.fence, pImageIndex);
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueuePresentKHR(
    VkQueue queue,
    VkPresentInfoKHR const* pPresentInfo)
{
    if (::vkQueueWaitIdle(queue) != VK_SUCCESS)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    Yukari::Submission Lock(queue);
    if (queue->Device->Lost || Yukari::ConsumeSemaphores(
            pPresentInfo->waitSemaphoreCount,
            pPresentInfo->pWaitSemaphores) != VK_SUCCESS)
    {
        queue->Device->Lost = true;
        return VK_ERROR_DEVICE_LOST;
    }
    VkResult Overall = VK_SUCCESS;
    for (uint32_t N = 0; N < pPresentInfo->swapchainCount; ++N)
    {
        auto Chain = Yukari::FromHandle<VkSwapchainKHR_T>(
            pPresentInfo->pSwapchains[N]);
        uint32_t Index = pPresentInfo->pImageIndices[N];
        VkResult Result = Chain->CheckSize();
        if (Index >= Chain->Count || !Chain->Acquired[Index] ||
            Chain->Images[Index].Layouts[0] != VK_IMAGE_LAYOUT_PRESENT_SRC_KHR)
        {
            Result = VK_ERROR_DEVICE_LOST;
        }
        if (Result == VK_SUCCESS)
        {
            ::CaptureFrame(Chain->Images[Index]);
            Result = Yukari::Present(Chain->Images[Index], Chain->Chain.Get());
        }
        if (Result == VK_ERROR_DEVICE_LOST)
        {
            queue->Device->Lost = true;
            return Result;
        }
        Chain->Acquired[Index] = false;
        if (pPresentInfo->pResults)
        {
            pPresentInfo->pResults[N] = Result;
        }
        if (Result != VK_SUCCESS && Overall != VK_ERROR_SURFACE_LOST_KHR)
        {
            Overall = Result;
        }
    }
    return Overall;
}
