/*
 * PROJECT:    Yukari
 * FILE:       Yukari10.cpp
 * PURPOSE:    Direct3D 10 backend
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include <d3d10_1.h>

Yukari::BackendInfo const Yukari::Backend =
{
    "D3D10", "Yukari for Direct3D 10", 0x18
};

HRESULT Yukari::CreateNativeDevice(
    _In_opt_ IDXGIAdapter* Adapter,
    NativeDevice& Native)
{
    if (Native.Options.Level != D3D_FEATURE_LEVEL_10_0)
    {
        return DXGI_ERROR_UNSUPPORTED;
    }
    ComPtr<ID3D10Device> Device;
    HRESULT Result = ::D3D10CreateDevice(
        Adapter,
        Adapter ? D3D10_DRIVER_TYPE_HARDWARE : D3D10_DRIVER_TYPE_WARP,
        nullptr,
        0,
        D3D10_SDK_VERSION,
        Device.GetAddressOf());
    if (FAILED(Result))
    {
        return Result;
    }

    ComPtr<ID3D10Device1> Extended;
    Result = Device.As(&Extended);
    D3D10_FEATURE_LEVEL1 Level = D3D10_FEATURE_LEVEL_10_0;
    if (Result == E_NOINTERFACE)
    {
        // The original D3D10CreateDevice contract is exactly 10.0.
        Trace("D3D10.0 runtime without ID3D10Device1");
    }
    else if (FAILED(Result))
    {
        return Result;
    }
    else
    {
        Level = Extended->GetFeatureLevel();
    }
    Trace("D3D10CreateDevice requested=0xA000 actual=0x%04X", Level);
    if (Level != D3D10_FEATURE_LEVEL_10_0)
    {
        return DXGI_ERROR_UNSUPPORTED;
    }

    UINT Flags = 0;
    constexpr UINT Required = D3D10_FORMAT_SUPPORT_TEXTURE2D |
        D3D10_FORMAT_SUPPORT_RENDER_TARGET | D3D10_FORMAT_SUPPORT_SHADER_SAMPLE;
    Native.Bgra = SUCCEEDED(Device->CheckFormatSupport(
        DXGI_FORMAT_B8G8R8A8_UNORM, &Flags)) && (Flags & Required) == Required;
    ProbeSamples(Device.Get(), Native, D3D10_FORMAT_SUPPORT_MULTISAMPLE_LOAD);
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
