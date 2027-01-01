/*
 * PROJECT:    Yukari
 * FILE:       Yukari11.cpp
 * PURPOSE:    Direct3D 11 backend
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include "Compiler.h"
#include <d3d11.h>

Yukari::BackendInfo const Yukari::Backend =
{
    "D3D11", "Yukari for Direct3D 11", 0x19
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
    D3D_FEATURE_LEVEL const Requested = Native.Options.Level;
    D3D_FEATURE_LEVEL Actual = {};
    ComPtr<ID3D11Device> Device;
    HRESULT Result = ::D3D11CreateDevice(
        Adapter,
        Adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_WARP,
        nullptr,
        0,
        &Requested,
        1,
        D3D11_SDK_VERSION,
        Device.GetAddressOf(),
        &Actual,
        nullptr);
    if (FAILED(Result))
    {
        return Result;
    }
    TraceIdentity("D3D11CreateDevice requested=0x%04X actual=0x%04X",
        Requested, Actual);
    if (Actual != Requested || Device->GetFeatureLevel() != Requested)
    {
        return DXGI_ERROR_UNSUPPORTED;
    }

    UINT Flags = 0;
    constexpr UINT Required = D3D11_FORMAT_SUPPORT_TEXTURE2D |
        D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
    Native.Bgra = SUCCEEDED(Device->CheckFormatSupport(
        DXGI_FORMAT_B8G8R8A8_UNORM, &Flags)) && (Flags & Required) == Required;
    ProbeSamples(Device.Get(), Native, D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD,
        D3D11_FORMAT_SUPPORT_SHADER_SAMPLE);
    ComPtr<ID3D11DeviceContext> Context;
    Device->GetImmediateContext(Context.GetAddressOf());
    Native.Commands = Context;
    D3D11_QUERY_DESC Description = {};
    Description.Query = D3D11_QUERY_EVENT;
    ComPtr<ID3D11Query> Event;
    Result = Device->CreateQuery(&Description, Event.GetAddressOf());
    if (FAILED(Result))
    {
        return Result;
    }
    Native.Event = Event;
    Description.Query = D3D11_QUERY_OCCLUSION;
    ComPtr<ID3D11Query> Occlusion;
    Result = Device->CreateQuery(&Description, Occlusion.GetAddressOf());
    if (FAILED(Result))
    {
        return Result;
    }
    Native.Occlusion = Occlusion;

    // Compute shaders and raw buffers are mandatory at FL11_0. The 4.x
    // capability query applies only to downlevel devices.
    if (Actual == D3D_FEATURE_LEVEL_11_0)
    {
        Native.Compute = ComputeMode::DirectCompute;
        return Device.As(&Native.Device);
    }
    D3D11_FEATURE_DATA_D3D10_X_HARDWARE_OPTIONS Options = {};
    Result = Device->CheckFeatureSupport(
        D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS,
        &Options,
        sizeof(Options));
    if (FAILED(Result) && Result != E_INVALIDARG)
    {
        return Result;
    }
    bool Supported = SUCCEEDED(Result) &&
        Options.ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x;
    TraceIdentity("DirectCompute 4.x supported=%u disabled=%u", Supported,
        Native.Options.DisableDirectCompute);
    if (Supported && !Native.Options.DisableDirectCompute)
    {
        Native.Compute = ComputeMode::DirectCompute;
    }
    else
    {
        Description.Query = D3D11_QUERY_PIPELINE_STATISTICS;
        ComPtr<ID3D11Query> Statistics;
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
    }
    return Device.As(&Native.Device);
}
