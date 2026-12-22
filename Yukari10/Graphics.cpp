/*
 * PROJECT:    Yukari
 * FILE:       Graphics.cpp
 * PURPOSE:    Direct3D 10 textures, graphics state, draws and presentation
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include "Queries.h"
#include <d3d10_1.h>
#include <cstring>
#include "SampleArray.h"

namespace
{
    struct Samples
    {
        using Description = D3D10_SHADER_RESOURCE_VIEW_DESC1;
        using Resource = ID3D10Resource;
        using Row = D3D10_TEXTURE1D_DESC;
        using Plane = D3D10_TEXTURE2D_DESC;
        using Texture1D = ID3D10Texture1D;
        using Texture2D = ID3D10Texture2D;
        using View = ID3D10ShaderResourceView;
        static constexpr UINT Cube = D3D10_RESOURCE_MISC_TEXTURECUBE;
        static constexpr UINT ShaderResource = D3D10_BIND_SHADER_RESOURCE;
        static constexpr UINT RenderTarget = D3D10_BIND_RENDER_TARGET;

        static HRESULT CreateView(ID3D10Device* Device, Resource* Texture,
            Description const& Info, Yukari::ComPtr<View>& Access)
        {
            if (Info.ViewDimension == D3D_SRV_DIMENSION_TEXTURECUBEARRAY)
            {
                Yukari::ComPtr<ID3D10Device1> Extended;
                auto Result = Device->QueryInterface(IID_PPV_ARGS(&Extended));
                if (FAILED(Result))
                {
                    return Result;
                }
                Yukari::ComPtr<ID3D10ShaderResourceView1> Array;
                Result = Extended->CreateShaderResourceView1(Texture, &Info,
                    &Array);
                Access = Array;
                return Result;
            }
            // All non-cube-array members retain the D3D10 layout.
            D3D10_SHADER_RESOURCE_VIEW_DESC Original;
            static_assert(sizeof(Original) <= sizeof(Info));
            ::memcpy(&Original, &Info, sizeof(Original));
            return Device->CreateShaderResourceView(Texture, &Original,
                &Access);
        }
    };

    ID3D10Device* GetDevice(Yukari::NativeDevice const& Native)
    {
        return static_cast<ID3D10Device*>(Native.Commands.Get());
    }

    D3D10_BLEND Factor(VkBlendFactor Value, bool Separate = false)
    {
        static constexpr D3D10_BLEND Values[] = {
            D3D10_BLEND_ZERO, D3D10_BLEND_ONE,
            D3D10_BLEND_SRC_COLOR, D3D10_BLEND_INV_SRC_COLOR,
            D3D10_BLEND_DEST_COLOR, D3D10_BLEND_INV_DEST_COLOR,
            D3D10_BLEND_SRC_ALPHA, D3D10_BLEND_INV_SRC_ALPHA,
            D3D10_BLEND_DEST_ALPHA, D3D10_BLEND_INV_DEST_ALPHA,
            D3D10_BLEND_BLEND_FACTOR, D3D10_BLEND_INV_BLEND_FACTOR,
            D3D10_BLEND_BLEND_FACTOR, D3D10_BLEND_INV_BLEND_FACTOR,
            D3D10_BLEND_SRC_ALPHA_SAT };
        if (Separate && Value == VK_BLEND_FACTOR_CONSTANT_ALPHA)
        {
            return D3D10_BLEND_SRC1_ALPHA;
        }
        if (Separate && Value == VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA)
        {
            return D3D10_BLEND_INV_SRC1_ALPHA;
        }
        return Values[Value];
    }

    VkResult Error(_In_ HRESULT Result)
    {
        Yukari::Trace("D3D10 graphics failed: 0x%08lX", Result);
        return Result == E_OUTOFMEMORY ? VK_ERROR_OUT_OF_DEVICE_MEMORY :
            VK_ERROR_DEVICE_LOST;
    }
}

VkResult Yukari::CreateVolume(VkImage_T& Image)
{
    auto Device = ::GetDevice(Image.Device->Native);
    D3D10_TEXTURE3D_DESC Info = {};
    Info.Width = Image.Size.width;
    Info.Height = Image.Size.height;
    Info.Depth = Image.Slices;
    Info.MipLevels = Image.Levels;
    Info.Format = TextureFormat(Image);
    Info.BindFlags = D3D10_BIND_SHADER_RESOURCE;
    if (!Image.SharedExponent())
    {
        Info.BindFlags |= D3D10_BIND_RENDER_TARGET;
    }
    ComPtr<ID3D10Texture3D> Texture;
    HRESULT Result = Device->CreateTexture3D(&Info, nullptr, &Texture);
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    if (Image.SharedExponent())
    {
        Image.Texture = Texture;
        return VK_SUCCESS;
    }
    ComPtr<ID3D10RenderTargetView> Target;
    Result = Device->CreateRenderTargetView(Texture.Get(), nullptr, &Target);
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    Image.Texture = Texture;
    Image.Target = Target;
    Trace("D3D10 volume format=%u size=%ux%ux%u", Image.Format,
        Info.Width, Info.Height, Info.Depth);
    return VK_SUCCESS;
}

VkResult Yukari::SampleVolume(VkImageView_T& View)
{
    auto Device = ::GetDevice(View.Image->Device->Native);
    auto Texture = static_cast<ID3D10Texture3D*>(View.Image->Texture.Get());
    D3D10_SHADER_RESOURCE_VIEW_DESC Info = {};
    Info.Format = ShaderViewFormat(*View.Image);
    Info.ViewDimension = D3D10_SRV_DIMENSION_TEXTURE3D;
    Info.Texture3D.MostDetailedMip = View.Base;
    Info.Texture3D.MipLevels = View.Count;
    ComPtr<ID3D10ShaderResourceView> Sample;
    HRESULT Result = Device->CreateShaderResourceView(Texture, &Info, &Sample);
    View.Sample = Sample;
    return SUCCEEDED(Result) ? VK_SUCCESS : ::Error(Result);
}

VkResult Yukari::TransferVolume(ImageCopy const& Copy)
{
    auto const& Native = Copy.Image->Device->Native;
    auto Device = ::GetDevice(Native);
    auto Texture = static_cast<ID3D10Texture3D*>(Copy.Image->Texture.Get());
    auto Host = Copy.Memory->Host + Copy.Offset;
    UINT X = Copy.Region.offset.x;
    UINT Y = Copy.Region.offset.y;
    auto Size = Copy.Region.extent;
    D3D10_BOX Box = { X, Y, Copy.Slice, X + Size.width, Y + Size.height,
        Copy.Slice + 1 };
    Trace("D3D10 image %s format=%u width=%u height=%u pitch=%u slice=%u",
        Copy.Read ? "read" : "upload", Copy.Image->Format,
        Size.width, Size.height, Copy.Pitch, Copy.Slice);
    if (!Copy.Read)
    {
        Device->UpdateSubresource(Texture, Copy.Level, &Box, Host, Copy.Pitch,
            Copy.Pitch * Size.height);
        return Complete(Native);
    }
    D3D10_TEXTURE3D_DESC Info = {};
    Info.Width = Size.width;
    Info.Height = Size.height;
    Info.Depth = 1;
    Info.MipLevels = 1;
    Info.Format = TextureFormat(*Copy.Image);
    Info.Usage = D3D10_USAGE_STAGING;
    Info.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    ComPtr<ID3D10Texture3D> Read;
    HRESULT Result = Device->CreateTexture3D(&Info, nullptr, &Read);
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    Device->CopySubresourceRegion(Read.Get(), 0, 0, 0, 0, Texture,
        Copy.Level, &Box);
    if (Complete(Native) != VK_SUCCESS)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    D3D10_MAPPED_TEXTURE3D Map = {};
    Result = Read->Map(0, D3D10_MAP_READ, 0, &Map);
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    for (UINT Row = 0; Row < Size.height; ++Row)
    {
        ::memcpy(Host + Row * Copy.Pitch,
            static_cast<uint8_t*>(Map.pData) + Row * Map.RowPitch,
            Size.width * Copy.Image->Bytes());
    }
    Read->Unmap(0);
    return VK_SUCCESS;
}

VkResult Yukari::CreateTexture(VkImage_T& Image)
{
    auto Device = ::GetDevice(Image.Device->Native);
    D3D10_TEXTURE2D_DESC Description = {};
    Description.Width = Image.Size.width;
    Description.Height = Image.Size.height;
    Description.MipLevels = Image.Levels;
    Description.ArraySize = 1;
    Description.SampleDesc.Count = Image.Samples;
    bool SampleOnly = Image.SharedExponent() || (Image.Depth() &&
        !Image.Stencil() && Image.Usage == VK_IMAGE_USAGE_SAMPLED_BIT);
    Description.Format = Image.EtcSrgb() ? DXGI_FORMAT_R8G8B8A8_TYPELESS :
        SampleOnly ? ShaderViewFormat(Image) : TextureFormat(Image);
    Description.BindFlags = SampleOnly ? 0 : Image.Depth() ?
        D3D10_BIND_DEPTH_STENCIL : D3D10_BIND_RENDER_TARGET;
    if (Image.Samples != VK_SAMPLE_COUNT_1_BIT ? !Image.Depth() :
        Packed16(Image.Format) || Image.Usage & (VK_IMAGE_USAGE_SAMPLED_BIT |
            VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
    {
        Description.BindFlags |= D3D10_BIND_SHADER_RESOURCE;
    }
    ComPtr<ID3D10Texture2D> Texture;
    HRESULT Result = Device->CreateTexture2D(&Description, nullptr, &Texture);
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    Image.Texture = Texture;
    if (SampleOnly)
    {
        return VK_SUCCESS;
    }
    auto Status = CreateAttachment(Image, 0, Image.Target);
    if (Status != VK_SUCCESS)
    {
        Image.Texture.Reset();
    }
    return Status;
}

VkResult Yukari::CreateAttachment(
    VkImage_T const& Image,
    uint32_t Level,
    ComPtr<IUnknown>& Target,
    uint32_t Slice)
{
    auto Device = ::GetDevice(Image.Device->Native);
    HRESULT Result;
    if (Image.Volume)
    {
        D3D10_RENDER_TARGET_VIEW_DESC View = {};
        View.Format = TextureFormat(Image);
        View.ViewDimension = D3D10_RTV_DIMENSION_TEXTURE3D;
        View.Texture3D.MipSlice = Level;
        View.Texture3D.FirstWSlice = Slice == UINT32_MAX ? 0 : Slice;
        View.Texture3D.WSize = Slice == UINT32_MAX ? Image.Planes(Level) : 1;
        ComPtr<ID3D10RenderTargetView> Color;
        Result = Device->CreateRenderTargetView(
            static_cast<ID3D10Texture3D*>(Image.Texture.Get()), &View, &Color);
        Target = Color;
        return SUCCEEDED(Result) ? VK_SUCCESS : ::Error(Result);
    }
    auto Texture = static_cast<ID3D10Texture2D*>(Image.Texture.Get());
    if (Image.Depth())
    {
        D3D10_DEPTH_STENCIL_VIEW_DESC View = {};
        View.Format = NativeFormat(Image.Format);
        View.ViewDimension = Image.Samples == VK_SAMPLE_COUNT_1_BIT ?
            D3D10_DSV_DIMENSION_TEXTURE2D : D3D10_DSV_DIMENSION_TEXTURE2DMS;
        View.Texture2D.MipSlice = Level;
        ComPtr<ID3D10DepthStencilView> Depth;
        Result = Device->CreateDepthStencilView(Texture, &View, &Depth);
        Target = Depth;
        if (SUCCEEDED(Result))
        {
            Trace("D3D10 depth format=%u resource=%u dsv=%u mip=%u",
                Image.Format, TextureFormat(Image), View.Format, Level);
        }
    }
    else
    {
        D3D10_RENDER_TARGET_VIEW_DESC View = {};
        View.Format = TextureFormat(Image);
        if (Slice == UINT32_MAX)
        {
            View.ViewDimension = Image.Samples == VK_SAMPLE_COUNT_1_BIT ?
                D3D10_RTV_DIMENSION_TEXTURE2D :
                D3D10_RTV_DIMENSION_TEXTURE2DMS;
            View.Texture2D.MipSlice = Level;
        }
        else if (Image.Samples == VK_SAMPLE_COUNT_1_BIT)
        {
            View.ViewDimension = D3D10_RTV_DIMENSION_TEXTURE2DARRAY;
            View.Texture2DArray.MipSlice = Level;
            View.Texture2DArray.FirstArraySlice = Slice;
            View.Texture2DArray.ArraySize = 1;
        }
        else
        {
            View.ViewDimension = D3D10_RTV_DIMENSION_TEXTURE2DMSARRAY;
            View.Texture2DMSArray.FirstArraySlice = Slice;
            View.Texture2DMSArray.ArraySize = 1;
        }
        ComPtr<ID3D10RenderTargetView> Color;
        Result = Device->CreateRenderTargetView(Texture, &View, &Color);
        Target = Color;
    }
    return SUCCEEDED(Result) ? VK_SUCCESS : ::Error(Result);
}

VkResult Yukari::PrepareSample(VkImageView_T const& View)
{
    auto Status = RefreshView(View);
    return Status == VK_SUCCESS ?
        RefreshArray<Samples>(::GetDevice(View.Image->Device->Native), View) :
        Status;
}

VkResult Yukari::SnapshotInput(VkImage_T const& Source, VkImage_T& Target)
{
    auto Device = ::GetDevice(Source.Device->Native);
    auto Texture = static_cast<ID3D10Texture2D*>(Source.Texture.Get());
    D3D10_TEXTURE2D_DESC Info;
    Texture->GetDesc(&Info);
    Info.BindFlags = D3D10_BIND_SHADER_RESOURCE;
    Info.MiscFlags = 0;
    ComPtr<ID3D10Texture2D> Copy;
    auto Result = Device->CreateTexture2D(&Info, nullptr, &Copy);
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    Device->CopyResource(Copy.Get(), Texture);
    Target = Source;
    Target.Target.Reset();
    Target.Texture = Copy;
    return VK_SUCCESS;
}

VkResult Yukari::CreateSampleView(VkImageView_T& View)
{
    auto Image = View.Image;
    auto Device = ::GetDevice(Image->Device->Native);
    if (View.Type != VK_IMAGE_VIEW_TYPE_2D)
    {
        auto Result = CreateArray<Samples>(Device, View);
        return SUCCEEDED(Result) ? VK_SUCCESS : ::Error(Result);
    }
    D3D10_SHADER_RESOURCE_VIEW_DESC Description = {};
    Description.Format = View.RawStencil ? DXGI_FORMAT_X32_TYPELESS_G8X24_UINT :
        ShaderViewFormat(*Image);
    if (Image->Samples == VK_SAMPLE_COUNT_1_BIT)
    {
        Description.ViewDimension = D3D10_SRV_DIMENSION_TEXTURE2D;
        Description.Texture2D.MostDetailedMip = View.Base;
        Description.Texture2D.MipLevels = View.Count;
    }
    else
    {
        Description.ViewDimension = D3D10_SRV_DIMENSION_TEXTURE2DMS;
    }
    ComPtr<ID3D10ShaderResourceView> Sample;
    HRESULT Result = Device->CreateShaderResourceView(
        static_cast<ID3D10Texture2D*>(Image->Texture.Get()),
        &Description, &Sample);
    View.Sample = Sample;
    return SUCCEEDED(Result) ? VK_SUCCESS : ::Error(Result);
}

VkResult Yukari::CreateTexels(
    NativeDevice const& Native,
    VkBufferView_T& View)
{
    auto Device = ::GetDevice(Native);
    D3D10_BUFFER_DESC Buffer = {};
    Buffer.ByteWidth = View.Bytes;
    Buffer.BindFlags = D3D10_BIND_SHADER_RESOURCE;
    ComPtr<ID3D10Buffer> Resource;
    HRESULT Result = Device->CreateBuffer(&Buffer, nullptr, &Resource);
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    D3D10_SHADER_RESOURCE_VIEW_DESC Description = {};
    Description.Format = TexelFormat(View.Format);
    Description.ViewDimension = D3D10_SRV_DIMENSION_BUFFER;
    Description.Buffer.NumElements = View.Bytes / TexelBytes(View.Format);
    ComPtr<ID3D10ShaderResourceView> Sample;
    Result = Device->CreateShaderResourceView(
        Resource.Get(), &Description, &Sample);
    View.Native.Resource = Resource;
    View.View = Sample;
    return SUCCEEDED(Result) ? VK_SUCCESS : ::Error(Result);
}

void Yukari::BindReadOnly(
    NativeDevice const& Native,
    _In_ uint32_t Slot,
    _In_ IUnknown* View)
{
    auto Context = ::GetDevice(Native);
    auto Resource = static_cast<ID3D10ShaderResourceView*>(View);
    Context->VSSetShaderResources(Slot, 1, &Resource);
    Context->PSSetShaderResources(Slot, 1, &Resource);
}

VkResult Yukari::CopyRegion(TextureCopy const& Copy)
{
    auto const& Native = Copy.Source->Device->Native;
    auto Context = ::GetDevice(Native);
    auto const& Region = Copy.Region;
    UINT X = Region.srcOffset.x;
    UINT Y = Region.srcOffset.y;
    UINT Z = Region.srcOffset.z;
    D3D10_BOX Box = { X, Y, Z, X + Region.extent.width,
        Y + Region.extent.height, Z + Region.extent.depth };
    Context->CopySubresourceRegion(
        static_cast<ID3D10Resource*>(Copy.Target->Texture.Get()),
        Region.dstSubresource.mipLevel, Region.dstOffset.x, Region.dstOffset.y,
        Region.dstOffset.z, static_cast<ID3D10Resource*>(
            Copy.Source->Texture.Get()), Region.srcSubresource.mipLevel,
        Copy.Source->Depth() ? nullptr : &Box);
    Trace("D3D10 texture copy %ux%ux%u srcZ=%u dstZ=%u", Region.extent.width,
        Region.extent.height, Region.extent.depth, Z, Region.dstOffset.z);
    return Complete(Native);
}

VkResult Yukari::TransferPixels(ImageCopy const& Copy)
{
    auto& Image = *Copy.Image;
    auto const& Native = Image.Device->Native;
    auto Device = ::GetDevice(Native);
    auto Context = Device;
    auto Texture = static_cast<ID3D10Texture2D*>(Image.Texture.Get());
    auto Host = Copy.NativeRow ? Copy.NativeRow :
        Copy.Memory->Host + Copy.Offset;
    uint32_t X = static_cast<uint32_t>(Copy.Region.offset.x);
    uint32_t Y = static_cast<uint32_t>(Copy.Region.offset.y);
    uint32_t Width = Copy.Region.extent.width;
    uint32_t Height = Copy.Region.extent.height;
    Trace("D3D10 image %s format=%u width=%u height=%u pitch=%u",
        Copy.Read ? "read" : "upload", Image.Format, Width, Height, Copy.Pitch);
    if (!Copy.Read)
    {
        if (Image.Depth() && Image.Target)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        D3D10_BOX Box = { X, Y, 0, X + Width, Y + Height, 1 };
        Context->UpdateSubresource(Texture, Copy.Level, &Box,
            Host, Copy.Pitch, 0);
        return Complete(Native);
    }
    // FL10 depth copies to staging cover a complete subresource.
    D3D10_TEXTURE2D_DESC Description = {};
    Texture->GetDesc(&Description);
    Description.Usage = D3D10_USAGE_STAGING;
    Description.BindFlags = 0;
    Description.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    ComPtr<ID3D10Texture2D> Staging;
    HRESULT Result = Device->CreateTexture2D(&Description, nullptr, &Staging);
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    Context->CopyResource(Staging.Get(), Texture);
    if (Complete(Native) != VK_SUCCESS)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    D3D10_MAPPED_TEXTURE2D Map = {};
    Result = Staging->Map(Copy.Level, D3D10_MAP_READ, 0, &Map);
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    for (uint32_t Row = 0; Row < Height; ++Row)
    {
        auto Pixels = static_cast<uint8_t*>(Map.pData) +
            (Y + Row) * Map.RowPitch + X * Image.Bytes();
        auto Data = Host + Row * Copy.Pitch;
        Copy.ReadRow(Data, Pixels);
    }
    Staging->Unmap(Copy.Level);
    return VK_SUCCESS;
}

VkResult Yukari::Present(
    VkImage_T const& Image,
    _In_ IDXGISwapChain* Chain)
{
    auto const& Native = Image.Device->Native;
    auto Context = ::GetDevice(Native);
    ComPtr<ID3D10Texture2D> Back;
    HRESULT Result = Chain->GetBuffer(0, IID_PPV_ARGS(&Back));
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    Context->CopyResource(Back.Get(),
        static_cast<ID3D10Texture2D*>(Image.Texture.Get()));
    Result = Chain->Present(1, 0);
    Trace("DXGI Present hr=0x%08lX", Result);
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    return Complete(Native);
}

void Yukari::Clear(
    VkFramebuffer_T::Attachment const& Target,
    VkClearValue const& Value,
    VkImageAspectFlags Aspects)
{
    auto Context = ::GetDevice(Target.Image->Device->Native);
    if (Target.Image->Depth())
    {
        Context->ClearDepthStencilView(
            static_cast<ID3D10DepthStencilView*>(Target.View.Get()),
            ((Aspects & VK_IMAGE_ASPECT_DEPTH_BIT) ? D3D10_CLEAR_DEPTH : 0) |
            ((Aspects & VK_IMAGE_ASPECT_STENCIL_BIT) ? D3D10_CLEAR_STENCIL : 0),
            Value.depthStencil.depth,
            static_cast<UINT8>(Value.depthStencil.stencil));
    }
    else
    {
        Context->ClearRenderTargetView(
            static_cast<ID3D10RenderTargetView*>(Target.View.Get()),
            Value.color.float32);
    }
}

VkResult Yukari::CreateSampler(
    NativeDevice const& Native,
    VkSamplerCreateInfo const& Info,
    VkSampler_T& Sampler)
{
    auto Device = ::GetDevice(Native);
    D3D10_SAMPLER_DESC Description = {};
    Description.Filter = static_cast<D3D10_FILTER>((Info.minFilter << 4) |
        (Info.magFilter << 2) | Info.mipmapMode |
        (Info.compareEnable ? D3D10_FILTER_COMPARISON_MIN_MAG_MIP_POINT : 0));
    using Address = D3D10_TEXTURE_ADDRESS_MODE;
    Description.AddressU = static_cast<Address>(Info.addressModeU + 1);
    Description.AddressV = static_cast<Address>(Info.addressModeV + 1);
    Description.AddressW = static_cast<Address>(Info.addressModeW + 1);
    Description.MinLOD = Info.minLod;
    Description.MaxLOD = Info.maxLod;
    Description.MipLODBias = Info.mipLodBias;
    Description.MaxAnisotropy = 1;
    Description.ComparisonFunc = Info.compareEnable ?
        static_cast<D3D10_COMPARISON_FUNC>(Info.compareOp + 1) :
        D3D10_COMPARISON_NEVER;
    if (Info.borderColor >= VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK)
    {
        Description.BorderColor[3] = 1.0f;
    }
    if (Info.borderColor >= VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE)
    {
        for (auto& Channel : Description.BorderColor)
        {
            Channel = 1.0f;
        }
    }
    ComPtr<ID3D10SamplerState> Object;
    HRESULT Result = Device->CreateSamplerState(&Description, &Object);
    if (SUCCEEDED(Result) && Info.compareEnable)
    {
        Trace("D3D10 comparison sampler op=%u", Description.ComparisonFunc);
    }
    Sampler.State = Object;
    return SUCCEEDED(Result) ? VK_SUCCESS : ::Error(Result);
}

void Yukari::SetTexture(
    NativeDevice const& Native,
    _In_ uint32_t Slot,
    VkImageView_T const& Image,
    VkSampler_T const& Sampler)
{
    auto Context = ::GetDevice(Native);
    auto View = static_cast<ID3D10ShaderResourceView*>(Image.Sample.Get());
    Context->VSSetShaderResources(Slot, 1, &View);
    Context->PSSetShaderResources(Slot, 1, &View);
    SetGraphicsSampler(Native, Slot, Sampler);
}

void Yukari::SetGraphicsSampler(
    NativeDevice const& Native,
    _In_ uint32_t Slot,
    VkSampler_T const& Sampler)
{
    auto Context = ::GetDevice(Native);
    auto State = static_cast<ID3D10SamplerState*>(Sampler.State.Get());
    Context->VSSetSamplers(Slot, 1, &State);
    Context->PSSetSamplers(Slot, 1, &State);
}

VkResult Yukari::CreateConstants(
    NativeDevice const& Native,
    ComPtr<IUnknown>& Target,
    _In_reads_bytes_(Bytes) void const* Data,
    _In_ uint32_t Bytes)
{
    auto Device = ::GetDevice(Native);
    D3D10_BUFFER_DESC Description = {};
    Description.ByteWidth = (Bytes + 15u) & ~15u;
    Description.Usage = D3D10_USAGE_DYNAMIC;
    Description.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
    Description.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
    ComPtr<ID3D10Buffer> Object;
    HRESULT Result = Device->CreateBuffer(&Description, nullptr, &Object);
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    void* Mapping = nullptr;
    Result = Object->Map(D3D10_MAP_WRITE_DISCARD, 0, &Mapping);
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    ::memcpy(Mapping, Data, Bytes);
    ::memset(static_cast<uint8_t*>(Mapping) + Bytes, 0,
        Description.ByteWidth - Bytes);
    Object->Unmap();
    Target = Object;
    return VK_SUCCESS;
}

VkResult Yukari::SetConstants(
    NativeDevice const& Native,
    DrawConstants& Constants,
    _In_ uint32_t Slot,
    _In_reads_bytes_(Bytes) void const* Data,
    _In_ uint32_t Bytes)
{
    auto& Target = Constants.Buffers[Slot];
    VkResult Result = CreateConstants(Native, Target, Data, Bytes);
    if (Result != VK_SUCCESS)
    {
        return Result;
    }
    auto Context = ::GetDevice(Native);
    auto Object = static_cast<ID3D10Buffer*>(Target.Get());
    Context->VSSetConstantBuffers(Slot, 1, &Object);
    Context->PSSetConstantBuffers(Slot, 1, &Object);
    return VK_SUCCESS;
}

VkResult Yukari::CreateGraphicsState(
    NativeDevice const& Native,
    VkGraphicsPipelineCreateInfo const& Info,
    _In_ ID3DBlob* Vertex,
    _In_opt_ ID3DBlob* Pixel,
    VkPipeline_T& Pipeline,
    GeneratedStages const& Stages)
{
    auto Device = ::GetDevice(Native);
    ComPtr<ID3D10VertexShader> Vs;
    ComPtr<ID3D10PixelShader> Ps;
    ComPtr<ID3D10InputLayout> Input;
    HRESULT Result = Device->CreateVertexShader(Vertex->GetBufferPointer(),
        Vertex->GetBufferSize(), &Vs);
    if (SUCCEEDED(Result) && Pixel)
    {
        Result = Device->CreatePixelShader(Pixel->GetBufferPointer(),
            Pixel->GetBufferSize(), &Ps);
    }
    if (SUCCEEDED(Result) && Stages.Coverage)
    {
        ComPtr<ID3D10PixelShader> Mask;
        Result = Device->CreatePixelShader(Stages.Coverage->GetBufferPointer(),
            Stages.Coverage->GetBufferSize(), &Mask);
        Pipeline.CoverageShader = Mask;
    }
    if (SUCCEEDED(Result) && Stages.Lines)
    {
        ComPtr<ID3D10GeometryShader> Lines;
        Result = Device->CreateGeometryShader(Stages.Lines->GetBufferPointer(),
            Stages.Lines->GetBufferSize(), &Lines);
        Pipeline.LineGeometry = Lines;
    }
    auto const& Layout = *Info.pVertexInputState;
    if (SUCCEEDED(Result) && Layout.vertexAttributeDescriptionCount)
    {
        D3D10_INPUT_ELEMENT_DESC Elements[VertexSlots] = {};
        uint32_t Count = Layout.vertexAttributeDescriptionCount;
        for (uint32_t Index = 0; Index < Count; ++Index)
        {
            auto const& Attribute = Layout.pVertexAttributeDescriptions[Index];
            bool Instance = Pipeline.InstanceRate[Attribute.binding];
            Elements[Index] = { "TEXCOORD", Attribute.location,
                VertexFormat(Attribute.format), Attribute.location,
                0, Instance ? D3D10_INPUT_PER_INSTANCE_DATA :
                    D3D10_INPUT_PER_VERTEX_DATA, Instance ? 1u : 0u };
        }
        Result = Device->CreateInputLayout(Elements, Count,
            Vertex->GetBufferPointer(), Vertex->GetBufferSize(), &Input);
    }
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    auto const& Raster = *Info.pRasterizationState;
    D3D10_RASTERIZER_DESC Rs = {};
    Rs.FillMode = D3D10_FILL_SOLID;
    Rs.CullMode = Raster.cullMode == VK_CULL_MODE_BACK_BIT ? D3D10_CULL_BACK :
        Raster.cullMode == VK_CULL_MODE_FRONT_BIT ? D3D10_CULL_FRONT :
        D3D10_CULL_NONE;
    Rs.FrontCounterClockwise = Raster.frontFace == VK_FRONT_FACE_COUNTER_CLOCKWISE;
    Rs.ScissorEnable = TRUE;
    Rs.DepthClipEnable = TRUE;
    Rs.MultisampleEnable = Pipeline.RasterSamples != VK_SAMPLE_COUNT_1_BIT;
    if (Raster.depthBiasEnable && !Pipeline.DynamicBias)
    {
        SetBias(Rs, Raster.depthBiasConstantFactor,
            Raster.depthBiasSlopeFactor);
        Rs.DepthBiasClamp = Raster.depthBiasClamp;
    }
    ComPtr<ID3D10RasterizerState> Rasterizer;
    Result = Device->CreateRasterizerState(&Rs, &Rasterizer);
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    if (Pipeline.StencilTest)
    {
        for (uint32_t I = 0; I < 2; ++I)
        {
            if (Raster.cullMode & (1u << I))
            {
                continue;
            }
            Rs.CullMode = I ? D3D10_CULL_FRONT : D3D10_CULL_BACK;
            ComPtr<ID3D10RasterizerState> Face;
            Result = Device->CreateRasterizerState(&Rs, &Face);
            if (FAILED(Result))
            {
                return ::Error(Result);
            }
            Pipeline.FaceRasterizers[I] = Face;
        }
    }
    D3D10_DEPTH_STENCIL_DESC Ds = {};
    Ds.DepthFunc = D3D10_COMPARISON_ALWAYS;
    auto Depth = Info.pDepthStencilState;
    if (!Pipeline.Discard && Depth && Depth->depthTestEnable)
    {
        Ds.DepthEnable = TRUE;
        Ds.DepthWriteMask = Depth->depthWriteEnable ?
            D3D10_DEPTH_WRITE_MASK_ALL : D3D10_DEPTH_WRITE_MASK_ZERO;
        Ds.DepthFunc = static_cast<D3D10_COMPARISON_FUNC>(
            Depth->depthCompareOp + 1);
    }
    if (!Pipeline.Discard && Depth && Depth->stencilTestEnable)
    {
        SetStencil(Ds, Depth->front, Depth->back);
    }
    ComPtr<ID3D10DepthStencilState> DepthState;
    Result = Device->CreateDepthStencilState(&Ds, &DepthState);
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    auto const& Blend = Pipeline.Blends[0];
    bool Coverage = Pipeline.AlphaToCoverage;
    if (Pipeline.BlendTargets > 1)
    {
        D3D10_BLEND_DESC1 Description = {};
        Description.AlphaToCoverageEnable = Coverage;
        Description.IndependentBlendEnable = TRUE;
        for (uint32_t I = 0; I < Pipeline.BlendTargets; ++I)
        {
            SetTargetBlend(Description.RenderTarget[I], Pipeline, I, ::Factor);
        }
        ComPtr<ID3D10Device1> Extended;
        ComPtr<ID3D10BlendState1> Object;
        Result = Native.Device.As(&Extended);
        if (SUCCEEDED(Result))
        {
            Result = Extended->CreateBlendState1(&Description, &Object);
        }
        if (FAILED(Result))
        {
            return ::Error(Result);
        }
        Trace("D3D10.1 independent blend targets=%u", Pipeline.BlendTargets);
        Pipeline.BlendState = Object;
    }
    else if (Coverage || (!Pipeline.Discard && Info.pColorBlendState &&
        (Blend.blendEnable || Blend.colorWriteMask != 15)))
    {
        D3D10_BLEND_DESC Description = {};
        Description.AlphaToCoverageEnable = Coverage;
        auto& State = Description;
        for (uint32_t I = 0; I < ColorSlots; ++I)
        {
            State.BlendEnable[I] = Blend.blendEnable;
            State.RenderTargetWriteMask[I] = static_cast<UINT8>(
                Blend.colorWriteMask);
        }
        bool Separate = Pipeline.SeparateAlpha;
        State.SrcBlend = Blend.blendEnable ?
            ::Factor(Blend.srcColorBlendFactor, Separate) : D3D10_BLEND_ONE;
        State.DestBlend = Blend.blendEnable ?
            ::Factor(Blend.dstColorBlendFactor, Separate) : D3D10_BLEND_ZERO;
        State.BlendOp = Blend.blendEnable ?
            static_cast<D3D10_BLEND_OP>(Blend.colorBlendOp + 1) :
            D3D10_BLEND_OP_ADD;
        State.SrcBlendAlpha = Blend.blendEnable ?
            ::Factor(Blend.srcAlphaBlendFactor) : D3D10_BLEND_ONE;
        State.DestBlendAlpha = Blend.blendEnable ?
            ::Factor(Blend.dstAlphaBlendFactor) : D3D10_BLEND_ZERO;
        State.BlendOpAlpha = Blend.blendEnable ?
            static_cast<D3D10_BLEND_OP>(Blend.alphaBlendOp + 1) :
            D3D10_BLEND_OP_ADD;
        ComPtr<ID3D10BlendState> Object;
        Result = Device->CreateBlendState(&Description, &Object);
        if (FAILED(Result))
        {
            return ::Error(Result);
        }
        Pipeline.BlendState = Object;
    }
    Pipeline.Shader = Vs;
    Pipeline.PixelShader = Ps;
    Pipeline.InputLayout = Input;
    Pipeline.Rasterizer = Rasterizer;
    Pipeline.DepthState = DepthState;
    return VK_SUCCESS;
}

VkResult Yukari::StreamIndices(NativeDevice const& Native,
    IndexStream const& Plan, ComPtr<IUnknown>& Indices)
{
    auto Device = ::GetDevice(Native);
    auto Bytes = Plan.Shader->GetBufferPointer();
    auto Size = Plan.Shader->GetBufferSize();
    D3D10_INPUT_ELEMENT_DESC Input = { "TEXCOORD", 0, DXGI_FORMAT_R16_UINT,
        0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0 };
    D3D10_SO_DECLARATION_ENTRY Output = { "TEXCOORD", 0, 0,
        static_cast<BYTE>(Plan.Width), 0 };
    Yukari::ComPtr<ID3D10InputLayout> Layout;
    Yukari::ComPtr<ID3D10VertexShader> Vertex;
    Yukari::ComPtr<ID3D10GeometryShader> Stream;
    Yukari::ComPtr<ID3D10Buffer> Expanded;
    D3D10_BUFFER_DESC Description = {};
    auto Pitch = Plan.Width * 4;
    Description.ByteWidth = Plan.Count * Pitch;
    Description.BindFlags = D3D10_BIND_STREAM_OUTPUT | D3D10_BIND_INDEX_BUFFER;
    HRESULT Result = Plan.Width == 1 ? Device->CreateInputLayout(
        &Input, 1, Bytes, Size, &Layout) : S_OK;
    if (SUCCEEDED(Result))
    {
        Result = Device->CreateVertexShader(Bytes, Size, &Vertex);
    }
    if (SUCCEEDED(Result))
    {
        Result = Device->CreateGeometryShaderWithStreamOutput(
            Bytes, Size, &Output, 1, Pitch, &Stream);
    }
    if (SUCCEEDED(Result))
    {
        Result = Device->CreateBuffer(&Description, nullptr, &Expanded);
    }
    if (FAILED(Result))
    {
        return ::Error(Result);
    }
    UINT Stride = 2;
    UINT Start = 0;
    Device->IASetInputLayout(Layout.Get());
    Device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
    if (Plan.Width == 1)
    {
        auto Buffer = static_cast<ID3D10Buffer*>(Plan.Source);
        Device->IASetVertexBuffers(0, 1, &Buffer, &Stride, &Plan.Offset);
    }
    else
    {
        auto Buffer = static_cast<ID3D10Buffer*>(Plan.Constants);
        auto View = static_cast<ID3D10ShaderResourceView*>(Plan.Source);
        Device->VSSetConstantBuffers(0, 1, &Buffer);
        Device->VSSetShaderResources(0, 1, &View);
    }
    Device->VSSetShader(Vertex.Get());
    Device->GSSetShader(Stream.Get());
    Device->SOSetTargets(1, Expanded.GetAddressOf(), &Start);
    Device->Draw(Plan.Count, Plan.First);
    Device->ClearState();
    Indices = Expanded;
    if (Plan.Width == 1)
    {
        Trace("D3D10 stream output R16 to R32 count=%u", Plan.Count);
    }
    else
    {
        Trace("D3D10 list stream count=%u width=%u", Plan.Count, Plan.Width);
    }
    return VK_SUCCESS;
}

VkResult Yukari::ExecuteDraw(NativeDevice const& Native, Draw const& Command)
{
    auto Device = ::GetDevice(Native);
    auto Context = Device;
    auto const& State = Command.State;
    auto Pipeline = State.Pipeline;
    ID3D10RenderTargetView* Targets[ColorSlots] = {};
    auto Count = Pipeline->Discard || !Pipeline->PixelShader ? 0u :
        State.Pass->ColorCount;
    for (uint32_t I = 0; I < Count; ++I)
    {
        auto Index = State.Pass->Ref(I).attachment;
        if (Index != VK_ATTACHMENT_UNUSED)
        {
            auto View = Command.Colors[I] ? Command.Colors[I] :
                State.Frame->Targets[Index].View.Get();
            Targets[I] = static_cast<ID3D10RenderTargetView*>(View);
        }
    }
    ID3D10DepthStencilView* Depth = nullptr;
    if (!Pipeline->Discard &&
        State.Pass->Depth.attachment != VK_ATTACHMENT_UNUSED)
    {
        auto const& Image = State.Frame->Targets[State.Pass->Depth.attachment];
        Depth = static_cast<ID3D10DepthStencilView*>(Image.View.Get());
    }
    auto const& View = State.Viewport;
    D3D10_VIEWPORT Viewport = {
        static_cast<INT>(View.x), static_cast<INT>(View.y),
        static_cast<UINT>(View.width), static_cast<UINT>(View.height),
        std::min(View.minDepth, View.maxDepth),
        std::max(View.minDepth, View.maxDepth) };
    auto const& Clip = State.Scissor;
    D3D10_RECT Scissor = { Clip.offset.x, Clip.offset.y,
        Clip.offset.x + static_cast<LONG>(Clip.extent.width),
        Clip.offset.y + static_cast<LONG>(Clip.extent.height) };
    IndexInput Indices;
    if (Command.Indexed)
    {
        VkResult Result = Indices.Prepare(Command);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    ComPtr<ID3D10Buffer> Inputs[VertexSlots + 1];
    for (uint32_t N = 0; N <= VertexSlots; ++N)
    {
        bool Index = N == VertexSlots;
        if (Index ? !Command.Indexed : !Pipeline->AttributeEnd[N])
        {
            continue;
        }
        if (Index && Command.List)
        {
            Inputs[N] = static_cast<ID3D10Buffer*>(Command.List);
            continue;
        }
        auto Buffer = Index ? State.Indices : State.Vertices[N];
        auto Memory = Buffer->Memory;
        // Whole local allocations can stay on the GPU. Keep suballocations
        // bounded to the Vulkan buffer and snapshot coherent mappings.
        if (!Memory->HostVisible && Buffer->Size == Memory->Size &&
            Memory->Size <= PartBytes)
        {
            Memory->AccessNative();
            Inputs[N] = static_cast<ID3D10Buffer*>(
                Memory->Parts[0].Resource.Get());
            Trace("D3D10 native IA index=%u bytes=%u", Index ? 1u : 0u,
                Buffer->Size);
            continue;
        }
        if (Memory->AccessMirror() != VK_SUCCESS)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        D3D10_BUFFER_DESC Description = {};
        Description.ByteWidth = Buffer->Size;
        Description.Usage = D3D10_USAGE_IMMUTABLE;
        Description.BindFlags = Index && !Indices.Widen ?
            D3D10_BIND_INDEX_BUFFER : D3D10_BIND_VERTEX_BUFFER;
        D3D10_SUBRESOURCE_DATA Data = {};
        Data.pSysMem = Buffer->Memory->Host + Buffer->Offset;
        HRESULT Result = Device->CreateBuffer(&Description, &Data, &Inputs[N]);
        if (FAILED(Result))
        {
            return ::Error(Result);
        }
    }
    if (Indices.Widen)
    {
        IndexStream Plan{ Indices.Widen, 1, Command.Count, Command.First,
            State.IndexOffset, Inputs[VertexSlots].Get() };
        ComPtr<IUnknown> Output;
        VkResult Result = StreamIndices(Native, Plan, Output);
        Inputs[VertexSlots] = static_cast<ID3D10Buffer*>(Output.Get());
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    DrawConstants Constants;
    VkResult Result = BindResources(Native, Command, Constants);
    if (Result == VK_SUCCESS)
    {
        Result = SetConstants(Native, Constants, PushSlot,
            State.FragmentPush, PushBytes);
    }
    if (Result == VK_SUCCESS)
    {
        auto Fragment = Constants.Buffers[PushSlot];
        Result = SetConstants(Native, Constants, PushSlot,
            State.VertexPush, PushBytes);
        Constants.VertexPush = Constants.Buffers[PushSlot];
        Constants.Buffers[PushSlot] = Fragment;
        auto Buffer = static_cast<ID3D10Buffer*>(Fragment.Get());
        Context->PSSetConstantBuffers(PushSlot, 1, &Buffer);
    }
    if (Result != VK_SUCCESS)
    {
        Context->ClearState();
        return Result;
    }
    if (Constants.VertexBase)
    {
        auto Base = static_cast<ID3D10Buffer*>(Constants.VertexBase.Get());
        Context->VSSetConstantBuffers(VertexBaseSlot, 1, &Base);
    }
    Context->IASetInputLayout(static_cast<ID3D10InputLayout*>(
        Pipeline->InputLayout.Get()));
    Constants.Vertex.Bind<ID3D10Buffer, ID3D10ShaderResourceView,
        ID3D10SamplerState>(Context, true);
    Constants.Pixel.Bind<ID3D10Buffer, ID3D10ShaderResourceView,
        ID3D10SamplerState>(Context, false);
    Context->IASetPrimitiveTopology(static_cast<D3D10_PRIMITIVE_TOPOLOGY>(
        Pipeline->Topology + 1));
    for (uint32_t N = 0; N < VertexSlots; ++N)
    {
        if (Pipeline->AttributeMask & (1u << N))
        {
            auto Binding = Pipeline->AttributeBinding[N];
            auto Offset = State.Offsets[Binding] + Pipeline->AttributeOffset[N];
            Context->IASetVertexBuffers(N, 1, Inputs[Binding].GetAddressOf(),
                &Pipeline->Stride[Binding], &Offset);
        }
    }
    if (Pipeline->LineGeometry)
    {
        auto Size = static_cast<ID3D10Buffer*>(Constants.LineViewport.Get());
        Context->GSSetConstantBuffers(0, 1, &Size);
        Context->GSSetShader(static_cast<ID3D10GeometryShader*>(
            Pipeline->LineGeometry.Get()));
    }
    Context->VSSetShader(static_cast<ID3D10VertexShader*>(
        Pipeline->Shader.Get()));
    Context->PSSetShader(static_cast<ID3D10PixelShader*>(
        Pipeline->PixelShader.Get()));
    auto Raster = static_cast<ID3D10RasterizerState*>(
        Pipeline->Rasterizer.Get());
    ComPtr<ID3D10RasterizerState> Bias;
    if (Pipeline->DynamicBias)
    {
        D3D10_RASTERIZER_DESC Info;
        Raster->GetDesc(&Info);
        SetBias(Info, State.DepthBias[0], State.DepthBias[2]);
        Info.DepthBiasClamp = State.DepthBias[1];
        auto Status = Device->CreateRasterizerState(&Info, &Bias);
        if (FAILED(Status))
        {
            Context->ClearState();
            return ::Error(Status);
        }
        Raster = Bias.Get();
    }
    Context->RSSetState(Raster);
    Context->RSSetViewports(1, &Viewport);
    Context->RSSetScissorRects(1, &Scissor);
    Context->OMSetBlendState(static_cast<ID3D10BlendState*>(
        Pipeline->BlendState.Get()), State.Blend, Pipeline->SampleMask);
    if (Pipeline->Blending)
    {
        Trace("D3D10 blend mask=%u separate=%u",
            Pipeline->Blends[0].colorWriteMask,
            Pipeline->SeparateAlpha ? 1u : 0u);
    }
    auto Ds = static_cast<ID3D10DepthStencilState*>(Pipeline->DepthState.Get());
    ComPtr<ID3D10DepthStencilState> Dynamic;
    if (Pipeline->StencilTest && (Pipeline->DynamicReadMask ||
        Pipeline->DynamicWriteMask))
    {
        D3D10_DEPTH_STENCIL_DESC Info;
        Ds->GetDesc(&Info);
        Info.StencilReadMask = static_cast<UINT8>(State.CompareMask[0]);
        Info.StencilWriteMask = static_cast<UINT8>(State.WriteMask[0]);
        auto Status = Device->CreateDepthStencilState(&Info, &Dynamic);
        if (FAILED(Status))
        {
            Context->ClearState();
            return ::Error(Status);
        }
        Ds = Dynamic.Get();
    }
    Context->OMSetDepthStencilState(Ds, State.Reference[0] & 255u);
    VkImage_T Dummy;
    if (!Pipeline->Discard && !Count && !Depth &&
        Pipeline->RasterSamples != VK_SAMPLE_COUNT_1_BIT)
    {
        Dummy.Device = State.Frame->Device;
        Dummy.Format = VK_FORMAT_R8G8B8A8_UNORM;
        Dummy.Size = State.Frame->Size;
        Dummy.Samples = Pipeline->RasterSamples;
        Result = CreateTexture(Dummy);
        if (Result != VK_SUCCESS)
        {
            Context->ClearState();
            return Result;
        }
        Targets[Count++] = static_cast<ID3D10RenderTargetView*>(
            Dummy.Target.Get());
    }
    if (Command.FragmentTarget)
    {
        Targets[Count++] = static_cast<ID3D10RenderTargetView*>(
            Command.FragmentTarget);
    }
    Context->OMSetRenderTargets(Count, Targets, Depth);
    if (Pipeline->RasterSamples != VK_SAMPLE_COUNT_1_BIT)
    {
        Trace("D3D10 samples=%u mask=0x%X", Pipeline->RasterSamples,
            Pipeline->SampleMask);
    }
    if (Count > 1)
    {
        Trace("D3D10 color slots=%u", Count);
    }
    if (Command.Samples)
    {
        static_cast<ID3D10Query*>(Native.Occlusion.Get())->Begin();
    }
    if (Command.Indexed)
    {
        Context->IASetIndexBuffer(Inputs[VertexSlots].Get(),
            Indices.Format, Indices.Offset);
        Context->DrawIndexedInstanced(Command.Count, Command.Instances,
            Indices.First, Command.BaseVertex, 0);
    }
    else
    {
        Context->DrawInstanced(Command.Count, Command.Instances, Command.First, 0);
    }
    if (Command.Samples)
    {
        Result = CollectSamples(Native, *Command.Samples);
    }
    Context->ClearState();
    Trace("D3D10 %s vertices=%u instances=%u depth=%u indexed=%u discard=%u",
        Command.Blit ? "blit" : "draw",
        Command.Count, Command.Instances, Depth ? 1u : 0u,
        Command.Indexed ? 1u : 0u, Pipeline->Discard ? 1u : 0u);
    return Result;
}
