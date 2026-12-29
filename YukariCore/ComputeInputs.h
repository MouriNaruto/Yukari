/*
 * PROJECT:    Yukari
 * FILE:       ComputeInputs.h
 * PURPOSE:    Typed input views on current native buffer ranges
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "YukariCore.h"

namespace Yukari
{
    // A coherent mapping can be written between two submissions without
    // any Vulkan call. A single dirty page invalidates the entire upload.
    // Reset before uploading, never after reading the host bytes. There is
    // no other cached range whose dirty pages the reset could discard.
    inline bool PrepareInput(
        VkDeviceMemory_T& Memory,
        uint32_t Offset,
        uint32_t Bytes,
        bool& Upload)
    {
        if (!Memory.HostVisible)
        {
            // A pending mirror write may include a future dispatch output.
            // Do not consume or clear its ownership while binding inputs.
            Upload = false;
            return Memory.Latest != VkDeviceMemory_T::Owner::Mirror ||
                Offset >= Memory.End ||
                Offset + Bytes <= Memory.First;
        }
        if (!Memory.WriteWatch)
        {
            return false;
        }
        uint32_t Base = Offset & ~(ReservationUnit - 1);
        auto Start = Memory.Host + Base;
        auto Length = Offset - Base + Bytes;
        if (!Upload)
        {
            void* Page = nullptr;
            ULONG_PTR Count = 1;
            DWORD Granularity = 0;
            if (::GetWriteWatch(0, Start, Length, &Page, &Count, &Granularity))
            {
                Memory.WriteWatch = false;
                Memory.Input.View.Reset();
                return false;
            }
            if (!Count)
            {
                return true;
            }
            Upload = true;
        }
        if (::ResetWriteWatch(Start, Length))
        {
            Memory.WriteWatch = false;
            Memory.Input.View.Reset();
            return false;
        }
        return true;
    }

    template<class Api>
    bool UseResidentInput(
        _In_ typename Api::Device* Device,
        _In_ typename Api::Context* Context,
        StorageSpan const& Span,
        typename Api::ViewDesc const& Description,
        ComPtr<typename Api::View>& Input)
    {
        auto Buffer = FromHandle<VkBuffer_T>(Span.Buffer);
        if (!Buffer || Span.Bytes < ResidentInputBytes)
        {
            return false;
        }
        // Ordered replay can replace Data with a private progress image.
        // A buffer handle alone is not proof that we are reading its bytes.
        auto& Memory = *Buffer->Memory;
        auto Begin = reinterpret_cast<uintptr_t>(Span.Data) -
            reinterpret_cast<uintptr_t>(Memory.Host);
        if (Begin < Buffer->Offset ||
            !Buffer->Contains(Begin - Buffer->Offset, Span.Bytes))
        {
            return false;
        }
        auto Offset = static_cast<uint32_t>(Begin);
        auto First = Offset % PartBytes;
        auto const& Part = Memory.Parts[Offset / PartBytes];
        if (!Part.Readable || Span.Bytes > PartBytes - First)
        {
            return false;
        }
        auto Resource = static_cast<typename Api::Buffer*>(Part.Resource.Get());
        auto& Cached = Memory.Input;
        bool Match = Cached.View && Cached.Offset == Offset &&
            Cached.Bytes == Span.Bytes && Cached.Format == Description.Format;
        ComPtr<typename Api::View> View;
        if (Match)
        {
            View = static_cast<typename Api::View*>(Cached.View.Get());
        }
        else
        {
            auto Range = Description;
            auto Unit = Range.Format == DXGI_FORMAT_R16_UINT ? 2u : 4u;
            Range.Buffer.FirstElement = First / Unit;
            if (FAILED(Device->CreateShaderResourceView(
                Resource,
                &Range,
                &View)))
            {
                return false;
            }
        }
        bool Upload = !Match;
        if (!PrepareInput(Memory, Offset, Span.Bytes, Upload))
        {
            return false;
        }
        if (Upload)
        {
            typename Api::Box Box = {};
            Box.left = First;
            Box.right = First + Span.Bytes;
            Box.bottom = 1;
            Box.back = 1;
            Context->UpdateSubresource(Resource, 0, &Box, Span.Data, 0, 0);
            Cached.Uploaded += Span.Bytes;
        }
        else
        {
            Cached.Reused += Span.Bytes;
        }
        Cached.Offset = Offset;
        Cached.Bytes = Span.Bytes;
        Cached.Format = Description.Format;
        Cached.View = View;
        Input = std::move(View);
        return true;
    }

    template<class Api>
    VkResult CreateComputeInput(
        _In_ typename Api::Device* Device,
        _In_ typename Api::Context* Context,
        StorageSpan const& Span,
        bool Half,
        ComPtr<typename Api::View>& Input)
    {
        typename Api::ViewDesc View = {};
        View.Format = Half ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
        View.ViewDimension = Api::BufferView;
        View.Buffer.NumElements = Span.Bytes / (Half ? 2 : 4);
        if (UseResidentInput<Api>(Device, Context, Span, View, Input))
        {
            return VK_SUCCESS;
        }
        typename Api::BufferDesc Info = {};
        Info.ByteWidth = Span.Bytes;
        Info.BindFlags = Api::Resource;
        Info.Usage = Api::Immutable;
        typename Api::InitialData Data = {};
        Data.pSysMem = Span.Data;
        ComPtr<typename Api::Buffer> Buffer;
        if (FAILED(Device->CreateBuffer(&Info, &Data, &Buffer)) ||
            FAILED(Device->CreateShaderResourceView(
                Buffer.Get(),
                &View,
                &Input)))
        {
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        return VK_SUCCESS;
    }
}
