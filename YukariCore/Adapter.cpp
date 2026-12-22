/*
 * PROJECT:    Yukari
 * FILE:       Adapter.cpp
 * PURPOSE:    Select and verify one DXGI adapter for an ICD instance
 *
 * LICENSE:    The MIT License
 */

#include "YukariCore.h"
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace
{
    template<DWORD Capacity>
    bool ReadSetting(
        _In_z_ wchar_t const* Name,
        wchar_t (&Value)[Capacity])
    {
        ::SetLastError(ERROR_SUCCESS);
        DWORD Length = ::GetEnvironmentVariableW(Name, Value, Capacity);
        if (!Length)
        {
            DWORD Error = ::GetLastError();
            return Error == ERROR_SUCCESS || Error == ERROR_ENVVAR_NOT_FOUND;
        }
        return Length < Capacity;
    }

    HRESULT SelectAdapter(Yukari::ComPtr<IDXGIAdapter>& Adapter,
        Yukari::DeviceOptions& Options)
    {
        wchar_t Disable[2] = {};
        wchar_t Guard[2] = {};
        wchar_t Level[8] = {};
        wchar_t Backend[16] = {};
        wchar_t Index[16] = {};
        if (!::ReadSetting(L"YUKARI_FEATURE_LEVEL", Level) ||
            (Level[0] && ::wcscmp(Level, L"10_0") &&
                ::wcscmp(Level, L"10_1") && ::wcscmp(Level, L"11_0")) ||
            !::ReadSetting(L"YUKARI_DISABLE_DIRECTCOMPUTE", Disable) ||
            (Disable[0] && Disable[0] != L'0' && Disable[0] != L'1') ||
            !::ReadSetting(L"YUKARI_GUARD_POLYGON_MODE", Guard) ||
            (Guard[0] && Guard[0] != L'0' && Guard[0] != L'1') ||
            !::ReadSetting(L"YUKARI_BACKEND", Backend) ||
            !::ReadSetting(L"YUKARI_ADAPTER_INDEX", Index))
        {
            return E_INVALIDARG;
        }
        Options.DisableDirectCompute = Disable[0] == L'1';
        Options.GuardPolygonMode = Guard[0] == L'1';
        if (!::wcscmp(Level, L"10_1"))
        {
            Options.Level = D3D_FEATURE_LEVEL_10_1;
        }
        else if (!::wcscmp(Level, L"11_0"))
        {
            if (Options.DisableDirectCompute)
            {
                return E_INVALIDARG;
            }
            Options.Level = D3D_FEATURE_LEVEL_11_0;
        }
        if (!::wcscmp(Backend, L"warp"))
        {
            if (Index[0])
            {
                return E_INVALIDARG;
            }
            Yukari::TraceIdentity("Selected warp");
            return S_OK;
        }
        if (Backend[0] && ::wcscmp(Backend, L"hardware"))
        {
            return E_INVALIDARG;
        }

        UINT Ordinal = 0;
        for (wchar_t const* Digit = Index; *Digit; ++Digit)
        {
            if (*Digit < L'0' || *Digit > L'9')
            {
                return E_INVALIDARG;
            }
            UINT Value = *Digit - L'0';
            if (Ordinal > (UINT_MAX - Value) / 10)
            {
                return E_INVALIDARG;
            }
            Ordinal = Ordinal * 10 + Value;
        }
        // DXGI 1.0 has no CreateDXGIFactory1 export. Keep the 1.1
        // enumeration order where available, without importing that symbol.
        auto Module = ::GetModuleHandleW(L"dxgi.dll");
        auto Create = reinterpret_cast<decltype(&::CreateDXGIFactory1)>(
            ::GetProcAddress(Module, "CreateDXGIFactory1"));
        Yukari::TraceIdentity("Selected hardware index=%u", Ordinal);
        if (Create)
        {
            Yukari::ComPtr<IDXGIFactory1> Factory;
            HRESULT Result = Create(IID_PPV_ARGS(&Factory));
            if (FAILED(Result))
            {
                return Result;
            }
            Yukari::ComPtr<IDXGIAdapter1> Selected;
            Result = Factory->EnumAdapters1(Ordinal, Selected.GetAddressOf());
            Adapter = Selected;
            return Result;
        }
        Yukari::ComPtr<IDXGIFactory> Factory;
        HRESULT Result = ::CreateDXGIFactory(IID_PPV_ARGS(&Factory));
        Yukari::Trace("DXGI 1.0 adapter enumeration");
        return FAILED(Result) ? Result :
            Factory->EnumAdapters(Ordinal, Adapter.GetAddressOf());
    }

    HRESULT GetDescription(
        _In_ IDXGIAdapter* Adapter,
        _Out_ DXGI_ADAPTER_DESC& Description,
        _Out_ bool& Software)
    {
        Software = false;
        HRESULT Result = Adapter->GetDesc(&Description);
        if (FAILED(Result))
        {
            return Result;
        }
        Yukari::ComPtr<IDXGIAdapter1> Extended;
        Result = Adapter->QueryInterface(IID_PPV_ARGS(&Extended));
        if (Result == E_NOINTERFACE)
        {
            // DXGI 1.0 enumerates hardware only and has no software flag.
            return S_OK;
        }
        DXGI_ADAPTER_DESC1 Details = {};
        if (SUCCEEDED(Result))
        {
            Result = Extended->GetDesc1(&Details);
            Software = (Details.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
        }
        return Result;
    }
}

VkResult Yukari::OpenAdapter(
    VkPhysicalDevice PhysicalDevice,
    NativeDevice& Native)
{
    Native.Options = PhysicalDevice->Options;
    HRESULT Result = CreateNativeDevice(PhysicalDevice->Adapter.Get(), Native);
    DXGI_ADAPTER_DESC Actual = {};
    ComPtr<IDXGIAdapter> Adapter;
    bool Software = false;
    if (SUCCEEDED(Result))
    {
        Result = Native.Device->GetAdapter(Adapter.GetAddressOf());
    }
    if (SUCCEEDED(Result))
    {
        Result = ::GetDescription(Adapter.Get(), Actual, Software);
    }
    if (FAILED(Result))
    {
        TraceIdentity("Native device creation failed: 0x%08lX", Result);
        return Result == E_OUTOFMEMORY ? VK_ERROR_OUT_OF_HOST_MEMORY :
            VK_ERROR_INITIALIZATION_FAILED;
    }

    LUID Expected = PhysicalDevice->Description.AdapterLuid;
    bool SameAdapter = Expected.LowPart == Actual.AdapterLuid.LowPart &&
        Expected.HighPart == Actual.AdapterLuid.HighPart;
    if (Software != !PhysicalDevice->Adapter ||
        (PhysicalDevice->IdentityKnown && !SameAdapter))
    {
        TraceIdentity("Unexpected adapter; no fallback");
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (!PhysicalDevice->IdentityKnown)
    {
        PhysicalDevice->Description = Actual;
        PhysicalDevice->IdentityKnown = true;
    }
    // Use the adapter of the actual D3D device, including the one chosen
    // by WARP. Reserve space for the Vulkan name's suffix and terminator.
    char Name[3 * ARRAYSIZE(Actual.Description) + 1] = {};
    Actual.Description[ARRAYSIZE(Actual.Description) - 1] = L'\0';
    if (!::WideCharToMultiByte(CP_UTF8, 0, Actual.Description, -1, Name,
            sizeof(Name), nullptr, nullptr) || !Name[0])
    {
        ::strcpy_s(Name, "Unknown adapter");
    }
    // The discovery probe runs before publication. Subsequent logical
    // devices never rewrite the name. Log the full DXGI description even
    // if a shorter UTF-8 prefix is needed for VkPhysicalDeviceProperties.
    if (!PhysicalDevice->Name[0])
    {
        constexpr char Suffix[] = ", NOT CONFORMANT)";
        size_t Limit = sizeof(PhysicalDevice->Name) -
            ::strlen(Backend.DisplayName) - 2 - sizeof(Suffix);
        while (Limit && (Name[Limit] & 0xc0) == 0x80)
        {
            --Limit;
        }
        ::sprintf_s(PhysicalDevice->Name, "%s (%.*s%s", Backend.DisplayName,
            static_cast<int>(Limit), Name, Suffix);
    }
    TraceIdentity(
        "Adapter type=%s vendor=0x%04X device=0x%04X "
        "luid=%08lX:%08lX compute=%u name=%s",
        Software ? "warp" : "hardware",
        Actual.VendorId,
        Actual.DeviceId,
        Actual.AdapterLuid.HighPart,
        Actual.AdapterLuid.LowPart,
        Native.Compute != ComputeMode::Unavailable ? 1u : 0u,
        Name);
    char const* Mode = "unavailable";
    if (Native.Compute == ComputeMode::IndependentVertices)
    {
        Mode = "independent-vertices";
    }
    else if (Native.Compute == ComputeMode::DirectCompute)
    {
        Mode = "direct-compute";
    }
    TraceIdentity("Compute mode=%s", Mode);
    TraceIdentity("BGRA storage=%s", Native.Bgra ? "native" : "rgba-swizzle");
    return VK_SUCCESS;
}

VkResult Yukari::DiscoverAdapter(VkPhysicalDevice PhysicalDevice)
{
    HRESULT Result = ::SelectAdapter(PhysicalDevice->Adapter,
        PhysicalDevice->Options);
    if (SUCCEEDED(Result) && PhysicalDevice->Adapter)
    {
        bool Software = false;
        Result = ::GetDescription(PhysicalDevice->Adapter.Get(),
            PhysicalDevice->Description, Software);
        PhysicalDevice->IdentityKnown = SUCCEEDED(Result);
        if (SUCCEEDED(Result) && Software)
        {
            Result = DXGI_ERROR_UNSUPPORTED;
        }
    }
    if (FAILED(Result))
    {
        TraceIdentity("Adapter selection failed: 0x%08lX", Result);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    NativeDevice Probe;
    VkResult Status = OpenAdapter(PhysicalDevice, Probe);
    if (Status == VK_SUCCESS)
    {
        PhysicalDevice->Compute = Probe.Compute;
        PhysicalDevice->Bgra = Probe.Bgra;
        PhysicalDevice->Samples = Probe.Samples;
        // Bound the shared allocation budget independently of free VRAM.
        // Leave room for the contiguous mirror, native backing and views.
        MEMORYSTATUSEX Memory = {};
        Memory.dwLength = sizeof(Memory);
        auto& Bytes = PhysicalDevice->HeapBytes;
        if (sizeof(void*) == 8 && ::GlobalMemoryStatusEx(&Memory))
        {
            while (Bytes < 8ull * 1024 * 1024 * 1024 &&
                2 * Bytes <= Memory.ullTotalPhys / 3)
            {
                Bytes *= 2;
            }
        }
        Trace("Heap bytes=%llu allocation=%u part=%u", Bytes,
            MaxResourceBytes, PartBytes);
    }
    return Status;
}
