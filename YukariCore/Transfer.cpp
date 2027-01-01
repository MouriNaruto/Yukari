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

// Keep all reads on the original snapshot. Only the destination window
// changes between passes. Native UAV programs update the complete resource
// in place and must never replay a subset of their atomic operations.
VkResult Yukari::Dispatch(
    NativeDevice const& Native,
    VkPipeline_T const& Pipeline,
    ComputeBindings const& Bindings,
    _In_ uint32_t X,
    _In_ uint32_t Y,
    _In_ uint32_t Z)
{
    OutputWindow Window;
    Window.Payload = Bindings.Output;
    auto Step = PartBytes / Pipeline.Lanes;
    if (Pipeline.CheckpointWords)
    {
        // Reserve the continuation texel and a complete checkpoint for
        // every group. The checkpoint follows the current window, not the
        // entire Vulkan descriptor, and starts empty on each replay.
        constexpr uint32_t Capacity = PointExtent * PointExtent - 1;
        uint64_t Groups = static_cast<uint64_t>(X) * Y * Z;
        uint64_t Threads = Pipeline.LocalSizeX * Pipeline.LocalSizeY *
            Pipeline.LocalSizeZ;
        auto Words = Pipeline.CheckpointWords + Pipeline.PrivateWords * Threads;
        if (Groups > (Capacity - 1) / Words)
        {
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        auto Available = Capacity - static_cast<uint32_t>(Groups * Words);
        Step = std::min(Step, Available * 4);
    }
    auto const& Output = Bindings.Output;
    auto Linear = Output.Bytes >= ResidentInputBytes ?
        Pipeline.LinearBytes(Bindings, Output.Bytes) : 0;
    if (Linear || Output.Resident)
    {
        // Slice only between complete groups. The shader still observes
        // the original descriptor length, grid size and invocation IDs.
        auto Bytes = Linear ? Linear : Output.Bytes;
        auto GroupBytes = Pipeline.LocalSizeX * 4;
        if (Linear)
        {
            Step -= Step % GroupBytes;
        }
        Window.Overwrite = Linear != 0;
        Window.Multiple = Bytes > Step;
        if (Linear && (Window.Multiple || Linear != Output.Bytes))
        {
            Trace("Linear output range=%u bytes=%u groupBytes=%u",
                Output.Bytes, Linear, GroupBytes);
        }
        // Rounding down by less than one workgroup per page can add
        // at most one more result at the maximum descriptor length.
        static_assert(StoragePages * MaxInvocations * 4 < PartBytes);
        NativeBuffer Results[StoragePages + 1];
        VkDeviceMemory_T* Memory = nullptr;
        uint32_t Begin = 0;
        std::unique_ptr<uint8_t[]> Private;
        if (Output.Resident)
        {
            Memory = FromHandle<VkBuffer_T>(Output.Buffer)->Memory;
            Begin = static_cast<uint32_t>(Output.Data - Memory->Host);
            Memory->AccessNative();
        }
        else if (Window.Multiple)
        {
            Private.reset(new (std::nothrow) uint8_t[Bytes]);
            if (!Private)
            {
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
        }
        uint32_t Count = 0;
        for (uint32_t At = 0; At < Bytes;)
        {
            Window.FirstGroup = At / GroupBytes;
            Window.FirstElement = At / 4;
            Window.Payload.Bytes = std::min(Step, Bytes - At);
            Window.Payload.Data = (Private ? Private.get() : Output.Data) + At;
            if (Output.Resident)
            {
                Window.Result = &Results[Count++];
            }
            if (Window.Multiple)
            {
                Trace("Storage window offset=%u bytes=%u", At,
                    Window.Payload.Bytes);
            }
            auto Status = DispatchWindow(
                Native,
                Pipeline,
                Bindings,
                Window,
                Linear ? Window.Payload.Bytes / GroupBytes : X,
                Y,
                Z);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
            At += Window.Payload.Bytes;
        }
        // No native destination is touched before every window succeeds.
        if (Output.Resident)
        {
            for (uint32_t At = 0; At < Bytes;)
            {
                auto Origin = At % Step;
                ::Window Part(*Memory, Begin + At,
                    std::min(Step - Origin, Bytes - At));
                Copy(Native, Results[At / Step], Origin,
                    Part.Buffer, Part.Offset, Part.Bytes);
                At += Part.Bytes;
            }
            Memory->MarkWritten(VkDeviceMemory_T::Owner::Native, Begin, Bytes);
            Trace("Compute resident output offset=%u bytes=%u windows=%u",
                Begin, Bytes, Count);
        }
        else if (Private)
        {
            ::memcpy(Output.Data, Private.get(), Bytes);
        }
        return VK_SUCCESS;
    }
    if (Pipeline.NativeGroups || Pipeline.ImageOutput || Output.Bytes <= Step)
    {
        return DispatchWindow(Native, Pipeline, Bindings, Window, X, Y, Z);
    }
    // Already deferred outputs are private until the last pass succeeds.
    // Only a direct destination needs another copy for window rollback.
    auto Destination = Output.Data;
    std::unique_ptr<uint8_t[]> Data;
    bool Deferred = false;
    for (uint32_t I = 0; I < Bindings.Passes; ++I)
    {
        Deferred |= Bindings.Snapshot[I].get() == Destination;
    }
    if (!Deferred)
    {
        Data.reset(new (std::nothrow) uint8_t[Output.Bytes]);
        if (!Data)
        {
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        Destination = Data.get();
        ::memcpy(Destination, Output.Data, Output.Bytes);
    }
    for (uint32_t At = 0; At < Output.Bytes;)
    {
        Window.FirstElement = At / (4 / Pipeline.Lanes);
        Window.Payload.Data = Destination + At;
        Window.Payload.Bytes = std::min(Step, Output.Bytes - At);
        Trace("Storage window offset=%u bytes=%u", At, Window.Payload.Bytes);
        auto Status = DispatchWindow(
            Native,
            Pipeline,
            Bindings,
            Window,
            X,
            Y,
            Z);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        At += Window.Payload.Bytes;
    }
    if (Data)
    {
        ::memcpy(Output.Data, Data.get(), Output.Bytes);
    }
    return VK_SUCCESS;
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
    // For a small transfer into a newer mirror, bring back just the
    // overwritten bytes. The rest of the mirror stays authoritative.
    // Same-allocation copies still need the original source on the GPU.
    bool Refresh = this->Source != &Output &&
        Output.Latest == VkDeviceMemory_T::Owner::Mirror &&
        this->Bytes < Output.End - Output.First;
    if (!Refresh)
    {
        Output.AccessNative(
            this->DestinationOffset,
            this->Source == &Output ? 0 : this->Bytes);
    }
    if (this->Source)
    {
        auto& Input = *this->Source;
        if (Input.HostVisible)
        {
            // Coherent mappings can change without an explicit flush.
            ::UploadRange(Input, this->SourceOffset, this->Bytes,
                Input.Host + this->SourceOffset);
        }
        else if (Input.Latest == VkDeviceMemory_T::Owner::Mirror)
        {
            // Only the copy source must be current. Keep a conservative
            // dirty interval if a middle slice splits it into two parts.
            auto First = std::max(Input.First, this->SourceOffset);
            auto End = std::min(Input.End, this->SourceOffset + this->Bytes);
            if (First < End)
            {
                ::UploadRange(Input, First, End - First, Input.Host + First);
                Trace(
                    "Local mirror upload offset=%u bytes=%u",
                    First,
                    End - First);
                if (First == Input.First)
                {
                    Input.First = End;
                }
                else if (End == Input.End)
                {
                    Input.End = First;
                }
                if (Input.First == Input.End)
                {
                    Input.Latest = VkDeviceMemory_T::Owner::Current;
                }
            }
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
    if (Output.HostVisible || Refresh)
    {
        auto Result = ::Readback(Output, this->DestinationOffset, this->Bytes);
        if (Refresh && Result == VK_SUCCESS)
        {
            Trace(
                "Local mirror download offset=%u bytes=%u",
                this->DestinationOffset,
                this->Bytes);
        }
        return Result;
    }
    Output.MarkWritten(VkDeviceMemory_T::Owner::Native,
        this->DestinationOffset, this->Bytes);
    return VK_SUCCESS;
}
