/*
 * PROJECT:    Yukari
 * FILE:       SampleArray.h
 * PURPOSE:    Bind a range of Vulkan layers as one native SM4 texture
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "Graphics.h"

namespace Yukari
{
    // A direct SRV into one layer remains the common path. Arrays and
    // cube maps need one native resource with the requested layer range.
    // Allocate just that range and refresh it at submission, not when the
    // descriptor is updated (which may precede its producer).
    template<class Api, class Device>
    HRESULT CreateArray(Device* Native, VkImageView_T& View)
    {
        auto Image = View.Image;
        auto Size = Image->Extent(View.Base);
        typename Api::Description Sample = {};
        Sample.Format = ShaderViewFormat(*Image);
        ComPtr<typename Api::Resource> Resource;
        HRESULT Result;
        if (Image->SingleRow)
        {
            typename Api::Row Info = {};
            Info.Width = Size.width;
            Info.ArraySize = View.Layers;
            Info.MipLevels = View.Count;
            Info.Format = TextureFormat(*Image);
            Info.BindFlags = Api::ShaderResource;
            ComPtr<typename Api::Texture1D> Rows;
            Result = Native->CreateTexture1D(&Info, nullptr, &Rows);
            if (View.Type == VK_IMAGE_VIEW_TYPE_1D_ARRAY)
            {
                Sample.ViewDimension = D3D_SRV_DIMENSION_TEXTURE1DARRAY;
                Sample.Texture1DArray.ArraySize = View.Layers;
                Sample.Texture1DArray.MipLevels = View.Count;
            }
            else
            {
                Sample.ViewDimension = D3D_SRV_DIMENSION_TEXTURE1D;
                Sample.Texture1D.MipLevels = View.Count;
            }
            Resource = Rows;
        }
        else
        {
            typename Api::Plane Info = {};
            Info.Width = Size.width;
            Info.Height = Size.height;
            Info.ArraySize = View.Layers;
            Info.MipLevels = View.Count;
            Info.SampleDesc.Count = Image->Samples;
            Info.Format = Image->EtcSrgb() ? DXGI_FORMAT_R8G8B8A8_TYPELESS :
                TextureFormat(*Image);
            Info.BindFlags = Api::ShaderResource;
            // SM4 integer point sampling selects a face and issues Load.
            // TextureCube has no Load method, so expose the six array slices.
            if (Image->Samples != VK_SAMPLE_COUNT_1_BIT)
            {
                if (Image->Device->Native.Options.ShaderModel() == 40)
                {
                    Info.BindFlags |= Api::RenderTarget;
                }
                if (View.SamplePlanes)
                {
                    Info.ArraySize *= Info.SampleDesc.Count;
                    Info.SampleDesc.Count = 1;
                    Sample.ViewDimension = D3D_SRV_DIMENSION_TEXTURE2DARRAY;
                    Sample.Texture2DArray.ArraySize = Info.ArraySize;
                    Sample.Texture2DArray.MipLevels = 1;
                }
                else
                {
                    Sample.ViewDimension = D3D_SRV_DIMENSION_TEXTURE2DMSARRAY;
                    Sample.Texture2DMSArray.ArraySize = View.Layers;
                }
            }
            else if ((View.Type == VK_IMAGE_VIEW_TYPE_CUBE ||
                View.Type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) &&
                !IntegerStorage(Image->Format))
            {
                Info.MiscFlags = Api::Cube;
                if (View.Type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY)
                {
                    Sample.ViewDimension = D3D_SRV_DIMENSION_TEXTURECUBEARRAY;
                    Sample.TextureCubeArray.NumCubes = View.Layers / 6;
                    Sample.TextureCubeArray.MipLevels = View.Count;
                }
                else
                {
                    Sample.ViewDimension = D3D_SRV_DIMENSION_TEXTURECUBE;
                    Sample.TextureCube.MipLevels = View.Count;
                }
            }
            else
            {
                Sample.ViewDimension = D3D_SRV_DIMENSION_TEXTURE2DARRAY;
                Sample.Texture2DArray.ArraySize = View.Layers;
                Sample.Texture2DArray.MipLevels = View.Count;
            }
            ComPtr<typename Api::Texture2D> Planes;
            Result = Native->CreateTexture2D(&Info, nullptr, &Planes);
            Resource = Planes;
        }
        if (FAILED(Result))
        {
            return Result;
        }
        ComPtr<typename Api::View> Access;
        Result = Api::CreateView(Native, Resource.Get(), Sample, Access);
        if (SUCCEEDED(Result) && View.Type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY)
        {
            Trace("Cube array cubes=%u levels=%u dimension=%u", View.Layers / 6,
                View.Count, Sample.ViewDimension);
        }
        View.Array = Resource;
        View.Sample = Access;
        return Result;
    }

    template<class Api, class Context>
    VkResult RefreshArray(Context* Commands, VkImageView_T const& View)
    {
        using Resource = typename Api::Resource;
        auto Target = static_cast<Resource*>(View.Array.Get());
        if (!Target)
        {
            return VK_SUCCESS;
        }
        if (View.Image->Samples != VK_SAMPLE_COUNT_1_BIT &&
            View.Image->Device->Native.Options.ShaderModel() == 40)
        {
            return DrawSampleArray(View);
        }
        for (uint32_t N = 0; N < View.Layers; ++N)
        {
            auto Image = View.Image->Layer(N);
            for (uint32_t I = 0; I < View.Count; ++I)
            {
                auto Mip = View.Base + I;
                auto Index = N * View.Count + I;
                if (Image->SingleRow)
                {
                    // D3D cannot copy a Texture2D to a Texture1D. Transfer
                    // the one row unchanged, with a completed staging read.
                    ImageCopy Copy;
                    Copy.Image = Image;
                    Copy.Level = Mip;
                    Copy.Region.extent = Image->Extent(Mip);
                    auto Unit = Packed16(Image->Format) ? 8u : Image->Bytes();
                    Copy.Pitch = Copy.Region.extent.width * Unit;
                    auto Data = std::unique_ptr<uint8_t[]>(
                        new (std::nothrow) uint8_t[Copy.Pitch]);
                    if (!Data)
                    {
                        return VK_ERROR_OUT_OF_HOST_MEMORY;
                    }
                    Copy.NativeRow = Data.get();
                    Copy.Read = true;
                    auto Status = TransferPixels(Copy);
                    if (Status != VK_SUCCESS)
                    {
                        return Status;
                    }
                    Commands->UpdateSubresource(Target, Index, nullptr,
                        Data.get(), Copy.Pitch, 0);
                }
                else
                {
                    Commands->CopySubresourceRegion(Target, Index, 0, 0, 0,
                        static_cast<Resource*>(Image->Texture.Get()), Mip,
                        nullptr);
                }
            }
        }
        Trace("SM4 sample copy type=%u first=%u layers=%u base=%u levels=%u",
            View.Type, View.FirstLayer, View.Layers, View.Base, View.Count);
        return Complete(View.Image->Device->Native);
    }
}
