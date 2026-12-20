/*
 * PROJECT:    Yukari
 * FILE:       Transfer.cpp
 * PURPOSE:    Ordered GPU transfers and coherent host readback
 *
 * LICENSE:    The MIT License
 */

#include "YukariCore.h"
#include <algorithm>

namespace
{
    // Offsets outside this file are allocation-relative. Each native box
    // is relative to just one resource, even for two different offsets in
    // the same allocation. The caller has checked the full logical range.
    struct Window
    {
        Yukari::NativeBuffer const& Buffer;
        uint32_t Offset;
        uint32_t Bytes;

        Window(VkDeviceMemory_T const& Memory, uint32_t First, uint32_t Count)
            : Buffer(Memory.Parts[First / Yukari::PartBytes]),
            Offset(First % Yukari::PartBytes),
            Bytes(std::min(Count, Yukari::PartBytes - this->Offset))
        {
        }
    };

    void UploadRange(VkDeviceMemory_T const& Memory, uint32_t Offset,
        uint32_t Bytes, void const* Data)
    {
        auto Source = static_cast<uint8_t const*>(Data);
        while (Bytes)
        {
            Window Part(Memory, Offset, Bytes);
            Yukari::Upload(Memory.Device->Native, Part.Buffer, Part.Offset,
                Part.Bytes, Source);
            Offset += Part.Bytes;
            Source += Part.Bytes;
            Bytes -= Part.Bytes;
        }
    }

    VkResult Readback(
        VkDeviceMemory_T& Memory,
        uint32_t Offset,
        uint32_t Bytes)
    {
        auto& Native = Memory.Device->Native;
        // Grow lazily. If the larger allocation is unavailable the original
        // staging buffer still provides a bounded, synchronous transfer.
        constexpr uint32_t Limit = 16u * 1024 * 1024;
        uint32_t Capacity = Native.StagingBytes;
        while (Capacity < Bytes && Capacity < Limit)
        {
            Capacity *= 2;
        }
        if (Capacity != Native.StagingBytes)
        {
            Yukari::NativeBuffer Staging;
            auto Result = Yukari::CreateBuffer(Native, Capacity, true, Staging);
            if (Result == VK_SUCCESS)
            {
                Native.Staging = std::move(Staging);
                Native.StagingBytes = Capacity;
            }
            else if (Result != VK_ERROR_OUT_OF_DEVICE_MEMORY)
            {
                return Result;
            }
        }
        while (Bytes)
        {
            Window Part(Memory, Offset, Bytes);
            auto Count = std::min(Part.Bytes, Native.StagingBytes);
            Yukari::Copy(Native, Part.Buffer, Part.Offset, Native.Staging,
                0, Count);
            if (Yukari::Complete(Native) != VK_SUCCESS ||
                Yukari::ReadStaging(Native, Count, Memory.Host + Offset) !=
                    VK_SUCCESS)
            {
                return VK_ERROR_DEVICE_LOST;
            }
            Offset += Count;
            Bytes -= Count;
        }
        return VK_SUCCESS;
    }

    /**
     * @brief Expand a single word using GPU copies. D3D cannot copy between
     *        two ranges of one buffer, so double through a scratch buffer.
     */
    void Fill(
        Yukari::NativeDevice const& Native,
        Yukari::NativeBuffer const& Buffer,
        uint32_t Offset,
        uint32_t Bytes,
        uint32_t Pattern)
    {
        Yukari::Upload(Native, Buffer, Offset, 4, &Pattern);
        uint32_t Available = 4;
        while (Available < Bytes)
        {
            uint32_t Count = std::min(Available, Bytes - Available);
            Yukari::Copy(Native, Buffer, Offset, Native.Scratch, 0, Count);
            Yukari::Copy(
                Native,
                Native.Scratch,
                0,
                Buffer,
                Offset + Available,
                Count);
            Available += Count;
        }
    }
}

void VkDeviceMemory_T::MarkWritten(
    Owner Side,
    uint32_t Offset,
    uint32_t Bytes)
{
    if (this->Latest == Owner::Current)
    {
        this->Latest = Side;
        this->First = Offset;
        this->End = Offset + Bytes;
    }
    else
    {
        this->First = std::min(this->First, Offset);
        this->End = std::max(this->End, Offset + Bytes);
    }
}

VkResult VkDeviceMemory_T::AccessMirror(
    uint32_t Offset,
    uint32_t WriteBytes)
{
    if (Offset > this->Size || WriteBytes > this->Size - Offset)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    if (this->HostVisible)
    {
        return VK_SUCCESS;
    }
    if (this->Latest == Owner::Native)
    {
        auto Bytes = this->End - this->First;
        auto Result = ::Readback(*this, this->First, Bytes);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        Yukari::Trace("Local mirror download offset=%u bytes=%u",
            this->First, Bytes);
        this->Latest = Owner::Current;
    }
    if (WriteBytes)
    {
        this->MarkWritten(Owner::Mirror, Offset, WriteBytes);
    }
    return VK_SUCCESS;
}

void VkDeviceMemory_T::AccessNative(
    uint32_t Offset,
    uint32_t OverwriteBytes)
{
    if (this->Latest != Owner::Mirror)
    {
        return;
    }
    if (Offset > this->First || Offset + OverwriteBytes < this->End)
    {
        auto Bytes = this->End - this->First;
        ::UploadRange(*this, this->First, Bytes, this->Host + this->First);
        Yukari::Trace("Local mirror upload offset=%u bytes=%u",
            this->First, Bytes);
    }
    this->Latest = Owner::Current;
}

VkResult Yukari::Transfer::Execute(NativeDevice const& Native) const
{
    char const* Operation = this->Source ? "Copy" :
        this->Update ? "Update" : "Fill";
    Trace(
        "Transfer %s source=%u destination=%u bytes=%u",
        Operation,
        this->SourceOffset,
        this->DestinationOffset,
        this->Bytes);
    auto& Output = *this->Destination;
    // For same-allocation copies the source may still need the dirty bytes.
    Output.AccessNative(this->DestinationOffset,
        this->Source == &Output ? 0 : this->Bytes);
    if (this->Source)
    {
        auto& Input = *this->Source;
        Input.AccessNative();
        if (Input.HostVisible)
        {
            // Coherent mappings can change without an explicit flush.
            ::UploadRange(Input, this->SourceOffset, this->Bytes,
                Input.Host + this->SourceOffset);
        }
        for (uint32_t Done = 0; Done < this->Bytes;)
        {
            ::Window From(Input, this->SourceOffset + Done, this->Bytes - Done);
            ::Window To(Output, this->DestinationOffset + Done, From.Bytes);
            uint32_t Count = To.Bytes;
            if (&From.Buffer == &To.Buffer)
            {
                Count = std::min(Count, TransferBytes);
                Copy(Native, From.Buffer, From.Offset, Native.Scratch, 0,
                    Count);
                Copy(Native, Native.Scratch, 0, To.Buffer, To.Offset, Count);
            }
            else
            {
                Copy(Native, From.Buffer, From.Offset, To.Buffer, To.Offset,
                    Count);
            }
            if (this->Bytes > PartBytes)
            {
                Trace("Copy part source=%u destination=%u bytes=%u",
                    this->SourceOffset + Done, this->DestinationOffset + Done,
                    Count);
            }
            Done += Count;
        }
    }
    else if (this->Update)
    {
        ::UploadRange(Output, this->DestinationOffset, this->Bytes,
            this->Update);
    }
    else
    {
        // After expanding one complete scratch block, reuse the pattern
        // across all remaining parts. No host-side expansion is needed.
        bool Ready = false;
        for (uint32_t Done = 0; Done < this->Bytes;)
        {
            ::Window To(Output, this->DestinationOffset + Done,
                this->Bytes - Done);
            auto Count = std::min(To.Bytes, TransferBytes);
            if (Ready)
            {
                Copy(Native, Native.Scratch, 0, To.Buffer, To.Offset, Count);
            }
            else
            {
                ::Fill(Native, To.Buffer, To.Offset, Count, this->Pattern);
                if (Count == TransferBytes && Done + Count < this->Bytes)
                {
                    Copy(Native, To.Buffer, To.Offset, Native.Scratch, 0,
                        Count);
                    Ready = true;
                }
            }
            Done += Count;
        }
    }
    Trace("Transfer path source=%s destination=%s bytes=%u",
        !this->Source ? "inline" : this->Source->HostVisible ?
            "visible" : "local",
        Output.HostVisible ? "visible" : "local", this->Bytes);
    if (Output.HostVisible)
    {
        return ::Readback(Output, this->DestinationOffset, this->Bytes);
    }
    Output.MarkWritten(VkDeviceMemory_T::Owner::Native,
        this->DestinationOffset, this->Bytes);
    return VK_SUCCESS;
}
