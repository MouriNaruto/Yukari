/*
 * PROJECT:    Yukari
 * FILE:       Yukari10.cpp
 * PURPOSE:    Direct3D 10 backend
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include "Compiler.h"
#include <Mile.Helpers.Base.h>
#include <d3d10_1.h>

Yukari::BackendInfo const Yukari::Backend =
{
    "D3D10", "Yukari for Direct3D 10", 0x18
};

void Yukari::SelectD3DCompiler(CompilerModule& Compiler)
{
    if (Compiler.TryLoad(
        L"D3DCompiler_47.dll",
        __uuidof(ID3D11ShaderReflection)))
    {
        return;
    }
#if defined(_M_IX86) || (defined(_M_X64) && !defined(_M_ARM64EC))
    Compiler.TryLoad(
        L"D3DCompiler_43.dll",
        __uuidof(ID3D11ShaderReflection43));
#endif
}

HRESULT Yukari::CreateNativeDevice(
    _In_opt_ IDXGIAdapter* Adapter,
    NativeDevice& Native)
{
    auto Requested = Native.Options.Level;
    auto Type = Adapter ? D3D10_DRIVER_TYPE_HARDWARE : D3D10_DRIVER_TYPE_WARP;
    ComPtr<ID3D10Device> Device;
    ComPtr<ID3D10Device1> Extended;
    HRESULT Result;
    if (Requested == D3D_FEATURE_LEVEL_10_1)
    {
        // The 10.1 runtime is not present on the original Vista release.
        static auto Module = ::MileLoadLibraryFromSystem32(L"d3d10_1.dll");
        static auto Create = Module ?
            reinterpret_cast<decltype(&::D3D10CreateDevice1)>(
                ::GetProcAddress(Module, "D3D10CreateDevice1")) : nullptr;
        if (!Create)
        {
            return DXGI_ERROR_UNSUPPORTED;
        }
        Result = Create(Adapter, Type, nullptr, 0, D3D10_FEATURE_LEVEL_10_1,
            D3D10_1_SDK_VERSION, Extended.GetAddressOf());
        if (FAILED(Result))
        {
            return Result;
        }
        Device = Extended;
    }
    else if (Requested == D3D_FEATURE_LEVEL_10_0)
    {
        Result = ::D3D10CreateDevice(Adapter, Type, nullptr, 0,
            D3D10_SDK_VERSION, Device.GetAddressOf());
        if (FAILED(Result))
        {
            return Result;
        }
        Result = Device.As(&Extended);
        if (Result == E_NOINTERFACE)
        {
            // The original D3D10CreateDevice contract is exactly 10.0.
            Trace("D3D10.0 runtime without ID3D10Device1");
        }
        else if (FAILED(Result))
        {
            return Result;
        }
    }
    else
    {
        return DXGI_ERROR_UNSUPPORTED;
    }
    auto Level = Extended ? Extended->GetFeatureLevel() :
        D3D10_FEATURE_LEVEL_10_0;
    TraceIdentity("D3D10CreateDevice%s requested=0x%04X actual=0x%04X",
        Requested == D3D_FEATURE_LEVEL_10_1 ? "1" : "", Requested, Level);
    if (static_cast<D3D_FEATURE_LEVEL>(Level) != Requested)
    {
        return DXGI_ERROR_UNSUPPORTED;
    }

    UINT Flags = 0;
    constexpr UINT Required = D3D10_FORMAT_SUPPORT_TEXTURE2D |
        D3D10_FORMAT_SUPPORT_RENDER_TARGET | D3D10_FORMAT_SUPPORT_SHADER_SAMPLE;
    Native.Bgra = SUCCEEDED(Device->CheckFormatSupport(
        DXGI_FORMAT_B8G8R8A8_UNORM, &Flags)) && (Flags & Required) == Required;
    ProbeSamples(Device.Get(), Native, D3D10_FORMAT_SUPPORT_MULTISAMPLE_LOAD,
        D3D10_FORMAT_SUPPORT_SHADER_SAMPLE);
    Native.Commands = Device;
    D3D10_QUERY_DESC Description = {};
    Description.Query = D3D10_QUERY_EVENT;
    ComPtr<ID3D10Query> Event;
    Result = Device->CreateQuery(&Description, Event.GetAddressOf());
    if (FAILED(Result))
    {
        return Result;
    }
    Native.Event = Event;
    Description.Query = D3D10_QUERY_OCCLUSION;
    ComPtr<ID3D10Query> Occlusion;
    Result = Device->CreateQuery(&Description, Occlusion.GetAddressOf());
    if (FAILED(Result))
    {
        return Result;
    }
    Native.Occlusion = Occlusion;
    Description.Query = D3D10_QUERY_PIPELINE_STATISTICS;
    ComPtr<ID3D10Query> Statistics;
    Result = Device->CreateQuery(&Description, Statistics.GetAddressOf());
    if (SUCCEEDED(Result))
    {
        Native.Statistics = Statistics;
        Native.Compute = ComputeMode::IndependentVertices;
    }
    else if (Result == E_OUTOFMEMORY)
    {
        return Result;
    }
    return Device.As(&Native.Device);
}
