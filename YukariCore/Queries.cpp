/*
 * PROJECT:    Yukari
 * FILE:       Queries.cpp
 * PURPOSE:    Query availability, publication and strided result transfers
 *
 * LICENSE:    The MIT License
 */

#include "Queries.h"
#include <cstring>

struct VkQueryPool_T
{
    struct Slot
    {
        uint64_t Value = 0;
        bool Available = false;
    };

    VkDevice Device = nullptr;
    VkQueryType Type = VK_QUERY_TYPE_OCCLUSION;
    uint32_t Count = 0;
    std::mutex Mutex;
    std::condition_variable Changed;

    Slot* Slots()
    {
        return Yukari::GetTail<Slot>(this);
    }

    bool Contains(uint32_t First, uint32_t Length) const
    {
        return First < this->Count && Length <= this->Count - First;
    }

    void Reset(uint32_t First, uint32_t Length)
    {
        std::lock_guard<std::mutex> Lock(this->Mutex);
        for (uint32_t I = 0; I < Length; ++I)
        {
            this->Slots()[First + I] = {};
        }
        Yukari::Trace("Query reset first=%u count=%u", First, Length);
    }

    void Publish(uint32_t Index, uint64_t Value)
    {
        std::lock_guard<std::mutex> Lock(this->Mutex);
        this->Slots()[Index] = { Value, true };
        this->Changed.notify_all();
        Yukari::Trace("Query available index=%u value=%llu", Index, Value);
    }
};

namespace
{
    VkResult Results(VkQueryPool_T& Pool, uint32_t First, uint32_t Count,
        VkDeviceSize Size, void* Data, VkDeviceSize Stride,
        VkQueryResultFlags Flags, VkBuffer_T* Buffer = nullptr,
        VkDeviceSize Offset = 0)
    {
        bool Availability =
            (Flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) != 0;
        bool Partial = (Flags & VK_QUERY_RESULT_PARTIAL_BIT) != 0;
        uint32_t Word = (Flags & VK_QUERY_RESULT_64_BIT) ? 8u : 4u;
        uint32_t Row = Availability ? Word * 2 : Word;
        // A single query may legally use zero or a huge unused stride.
        if (!Pool.Contains(First, Count) || !Count || Size < Row ||
            (Count > 1 && (Stride < Row ||
                Stride > (Size - Row) / (Count - 1))))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        auto Device = Pool.Device;
        VkResult Result = VK_SUCCESS;
        for (uint32_t I = 0; I < Count; ++I)
        {
            VkQueryPool_T::Slot Entry;
            {
                std::unique_lock<std::mutex> Lock(Pool.Mutex);
                auto const& Slot = Pool.Slots()[First + I];
                while (!Slot.Available && (Flags & VK_QUERY_RESULT_WAIT_BIT))
                {
                    if (Device->Lost)
                    {
                        return VK_ERROR_DEVICE_LOST;
                    }
                    Pool.Changed.wait_for(Lock, std::chrono::milliseconds(10));
                }
                Entry = Slot;
            }
            // An unavailable non-partial result must not overwrite the
            // caller's old value. Availability, if requested, is still 0.
            bool Write = Entry.Available || Partial;
            uint32_t Skip = Write ? 0 : Word;
            if (!Write)
            {
                Result = VK_NOT_READY;
                if (!Availability)
                {
                    continue;
                }
            }
            uint64_t Ready = Entry.Available ? 1u : 0u;
            uint8_t Bytes[16];
            ::memcpy(Bytes, &Entry.Value, Word);
            ::memcpy(Bytes + Word, &Ready, Word);
            auto Position = Stride * I + Skip;
            if (Buffer)
            {
                // Follow the same native upload and coherence path as a
                // buffer update. Do not touch stride padding or guards.
                Yukari::Transfer Transfer;
                Transfer.Destination = Buffer->Memory;
                Transfer.DestinationOffset = Buffer->Offset +
                    static_cast<uint32_t>(Offset + Position);
                Transfer.Update = Bytes + Skip;
                Transfer.Bytes = Row - Skip;
                auto Status = Transfer.Execute(Device->Native);
                if (Status != VK_SUCCESS)
                {
                    return Status;
                }
            }
            else
            {
                ::memcpy(static_cast<uint8_t*>(Data) + Position,
                    Bytes + Skip, Row - Skip);
            }
        }
        Yukari::Trace("Query %s first=%u count=%u word=%u stride=%llu "
            "offset=%llu flags=%u status=%d", Buffer ? "copy" : "get",
            First, Count, Word, Stride, Offset, Flags, Result);
        return Buffer ? VK_SUCCESS : Result;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateQueryPool(
    VkDevice device,
    VkQueryPoolCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkQueryPool* pQueryPool)
{
    *pQueryPool = VK_NULL_HANDLE;
    auto Type = pCreateInfo->queryType;
    if (pCreateInfo->flags || (Type != VK_QUERY_TYPE_OCCLUSION &&
        Type != VK_QUERY_TYPE_TIMESTAMP))
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    using Slot = VkQueryPool_T::Slot;
    auto Count = pCreateInfo->queryCount;
    if (!Count || Count > SIZE_MAX / sizeof(Slot))
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    auto Pool = Yukari::Allocate<VkQueryPool_T, Slot>(pAllocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, Count * sizeof(Slot));
    if (!Pool)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Pool->Device = device;
    Pool->Type = Type;
    Pool->Count = Count;
    for (uint32_t I = 0; I < Count; ++I)
    {
        ::new (Pool->Slots() + I) Slot();
    }
    *pQueryPool = Yukari::ToHandle<VkQueryPool>(Pool);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyQueryPool(
    VkDevice device,
    VkQueryPool queryPool,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(Yukari::FromHandle<VkQueryPool_T>(queryPool), pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetQueryPoolResults(
    VkDevice device,
    VkQueryPool queryPool,
    uint32_t firstQuery,
    uint32_t queryCount,
    size_t dataSize,
    void* pData,
    VkDeviceSize stride,
    VkQueryResultFlags flags)
{
    if (device->Lost)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    auto Pool = Yukari::FromHandle<VkQueryPool_T>(queryPool);
    return ::Results(*Pool, firstQuery, queryCount, dataSize, pData, stride,
        flags);
}

VKAPI_ATTR void VKAPI_CALL vkResetQueryPoolEXT(
    VkDevice device,
    VkQueryPool queryPool,
    uint32_t firstQuery,
    uint32_t queryCount)
{
    auto Pool = Yukari::FromHandle<VkQueryPool_T>(queryPool);
    if (device->HostQueryReset && Pool->Device == device &&
        Pool->Contains(firstQuery, queryCount))
    {
        Yukari::Trace("Host query reset first=%u count=%u", firstQuery,
            queryCount);
        Pool->Reset(firstQuery, queryCount);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdResetQueryPool(
    VkCommandBuffer commandBuffer,
    VkQueryPool queryPool,
    uint32_t firstQuery,
    uint32_t queryCount)
{
    if (auto Item = Yukari::RecordQuery(commandBuffer))
    {
        *Item = { Yukari::QueryCommand::Operation::Reset,
            Yukari::FromHandle<VkQueryPool_T>(queryPool), firstQuery,
            queryCount };
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdBeginQuery(
    VkCommandBuffer commandBuffer,
    VkQueryPool queryPool,
    uint32_t query,
    VkQueryControlFlags flags)
{
    if (auto Item = Yukari::RecordQuery(commandBuffer))
    {
        *Item = { Yukari::QueryCommand::Operation::Begin,
            Yukari::FromHandle<VkQueryPool_T>(queryPool), query,
            Yukari::QueryViews(commandBuffer) };
        Item->Flags = flags;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdEndQuery(
    VkCommandBuffer commandBuffer,
    VkQueryPool queryPool,
    uint32_t query)
{
    if (auto Item = Yukari::RecordQuery(commandBuffer))
    {
        *Item = { Yukari::QueryCommand::Operation::End,
            Yukari::FromHandle<VkQueryPool_T>(queryPool), query,
            Yukari::QueryViews(commandBuffer) };
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdWriteTimestamp(
    VkCommandBuffer commandBuffer,
    VkPipelineStageFlagBits pipelineStage,
    VkQueryPool queryPool,
    uint32_t query)
{
    // The serialized executor finishes earlier commands before sampling.
    UNREFERENCED_PARAMETER(pipelineStage);
    if (auto Item = Yukari::RecordQuery(commandBuffer))
    {
        *Item = { Yukari::QueryCommand::Operation::Timestamp,
            Yukari::FromHandle<VkQueryPool_T>(queryPool), query,
            Yukari::QueryViews(commandBuffer) };
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyQueryPoolResults(
    VkCommandBuffer commandBuffer,
    VkQueryPool queryPool,
    uint32_t firstQuery,
    uint32_t queryCount,
    VkBuffer dstBuffer,
    VkDeviceSize dstOffset,
    VkDeviceSize stride,
    VkQueryResultFlags flags)
{
    if (auto Item = Yukari::RecordQuery(commandBuffer))
    {
        *Item = { Yukari::QueryCommand::Operation::Copy,
            Yukari::FromHandle<VkQueryPool_T>(queryPool), firstQuery,
            queryCount, Yukari::FromHandle<VkBuffer_T>(dstBuffer), dstOffset,
            stride, flags };
    }
}

VkResult Yukari::QueryCommand::Execute(QueryState& State) const
{
    if (!Pool || !Pool->Contains(First, Count))
    {
        return VK_ERROR_DEVICE_LOST;
    }
    switch (Type)
    {
    case Operation::Reset:
        Pool->Reset(First, Count);
        return VK_SUCCESS;
    case Operation::Begin:
        if (State.Active || Pool->Type != VK_QUERY_TYPE_OCCLUSION || Flags)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        State = { Pool, First, Count };
        Trace("Query begin index=%u", First);
        return VK_SUCCESS;
    case Operation::End:
        if (State.Active != Pool || State.Index != First ||
            State.Count != Count)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        for (uint32_t I = 0; I < Count; ++I)
        {
            Pool->Publish(First + I, State.Samples[I]);
        }
        State = {};
        return VK_SUCCESS;
    case Operation::Timestamp:
    {
        uint64_t Ticks = 0;
        if (Pool->Type != VK_QUERY_TYPE_TIMESTAMP ||
            ReadTimestamp(Pool->Device->Native, Ticks) != VK_SUCCESS)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        for (uint32_t I = 0; I < Count; ++I)
        {
            Pool->Publish(First + I, Ticks);
        }
        return VK_SUCCESS;
    }
    case Operation::Copy:
        if (!Buffer || !Buffer->Contains(Offset, 1) ||
            !(Buffer->Usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT))
        {
            return VK_ERROR_DEVICE_LOST;
        }
        return ::Results(*Pool, First, Count, Buffer->Size - Offset, nullptr,
            Stride, Flags, Buffer, Offset);
    }
    return VK_ERROR_DEVICE_LOST;
}
