/*
 * PROJECT:    Yukari
 * FILE:       Buffer.cpp
 * PURPOSE:    Direct3D 11 buffer transfers and staging readback
 *
 * LICENSE:    The MIT License
 */

#include "YukariCore.h"
#include <d3d11.h>
#include <cstring>

namespace
{
    ID3D11Buffer* Resource(Yukari::NativeBuffer const& Buffer)
    {
        return static_cast<ID3D11Buffer*>(Buffer.Resource.Get());
    }
}

void Yukari::FlushReleases(NativeDevice const& Native)
{
    static_cast<ID3D11DeviceContext*>(Native.Commands.Get())->Flush();
}

VkResult Yukari::CreateBuffer(
    NativeDevice const& Native,
    _In_ uint32_t Bytes,
    _In_ bool Staging,
    NativeBuffer& Buffer,
    _In_ bool Geometry)
{
    ComPtr<ID3D11Device> Device;
    if (FAILED(Native.Device.As(&Device)))
    {
        return VK_ERROR_DEVICE_LOST;
    }
    D3D11_BUFFER_DESC Description = {};
    Description.ByteWidth = Bytes;
    Description.BindFlags = Geometry ?
        D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER : 0;
    Description.Usage = Staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
    Description.CPUAccessFlags = Staging ? D3D11_CPU_ACCESS_READ : 0;
    ComPtr<ID3D11Buffer> Object;
    if (!Staging && Bytes >= ResidentInputBytes)
    {
        auto Readable = Description;
        Readable.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
        if (SUCCEEDED(Device->CreateBuffer(&Readable, nullptr, &Object)))
        {
            Buffer.Resource = Object;
            Buffer.Readable = true;
            return VK_SUCCESS;
        }
    }
    HRESULT Result = Device->CreateBuffer(
        &Description,
        nullptr,
        Object.GetAddressOf());
    if (FAILED(Result))
    {
        Trace("D3D11 CreateBuffer failed: 0x%08lX", Result);
        return Result == E_OUTOFMEMORY ? VK_ERROR_OUT_OF_DEVICE_MEMORY :
            VK_ERROR_DEVICE_LOST;
    }
    Buffer.Resource = Object;
    Buffer.Readable = false;
    return VK_SUCCESS;
}

void Yukari::Upload(
    NativeDevice const& Native,
    NativeBuffer const& Destination,
    _In_ uint32_t Offset,
    _In_ uint32_t Bytes,
    _In_reads_bytes_(Bytes) void const* Data)
{
    auto Context = static_cast<ID3D11DeviceContext*>(Native.Commands.Get());
    D3D11_BOX Region = { Offset, 0, 0, Offset + Bytes, 1, 1 };
    Context->UpdateSubresource(::Resource(Destination), 0, &Region, Data, 0, 0);
    Trace("D3D11 UpdateSubresource bytes=%u", Bytes);
}

void Yukari::Copy(
    NativeDevice const& Native,
    NativeBuffer const& Source,
    _In_ uint32_t SourceOffset,
    NativeBuffer const& Destination,
    _In_ uint32_t DestinationOffset,
    _In_ uint32_t Bytes)
{
    auto Context = static_cast<ID3D11DeviceContext*>(Native.Commands.Get());
    D3D11_BOX Region = { SourceOffset, 0, 0, SourceOffset + Bytes, 1, 1 };
    Context->CopySubresourceRegion(
        ::Resource(Destination),
        0,
        DestinationOffset,
        0,
        0,
        ::Resource(Source),
        0,
        &Region);
    Trace("D3D11 CopySubresourceRegion bytes=%u", Bytes);
}

VkResult Yukari::ReadStaging(
    NativeDevice const& Native,
    _In_ uint32_t Bytes,
    _Out_writes_bytes_(Bytes) void* Data)
{
    auto Context = static_cast<ID3D11DeviceContext*>(Native.Commands.Get());
    ID3D11Buffer* Buffer = ::Resource(Native.Staging);
    D3D11_MAPPED_SUBRESOURCE Mapped = {};
    if (FAILED(Context->Map(
            Buffer,
            0,
            D3D11_MAP_READ,
            D3D11_MAP_FLAG_DO_NOT_WAIT,
            &Mapped)))
    {
        return VK_ERROR_DEVICE_LOST;
    }
    ::memcpy(Data, Mapped.pData, Bytes);
    Context->Unmap(Buffer, 0);
    Trace("D3D11 staging readback bytes=%u", Bytes);
    return VK_SUCCESS;
}
