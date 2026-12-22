/*
 * PROJECT:    Yukari
 * FILE:       Queries.h
 * PURPOSE:    Recorded query operations and per-submission visibility
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "YukariCore.h"

struct VkQueryPool_T;

namespace Yukari
{
    struct QueryState
    {
        VkQueryPool_T* Active = nullptr;
        uint32_t Index = 0;
        uint32_t Count = 0;
        uint64_t Samples[MaxViews] = {};
    };

    struct QueryCommand
    {
        enum class Operation
        {
            Reset,
            Begin,
            End,
            Copy,
            Timestamp
        };

        Operation Type;
        VkQueryPool_T* Pool;
        uint32_t First;
        uint32_t Count;
        VkBuffer_T* Buffer = nullptr;
        VkDeviceSize Offset = 0;
        VkDeviceSize Stride = 0;
        VkQueryResultFlags Flags = 0;

        VkResult Execute(QueryState& State) const;
    };

    uint32_t QueryViews(VkCommandBuffer Commands);
    QueryCommand* RecordQuery(VkCommandBuffer Commands);
    VkResult CollectSamples(NativeDevice const& Native, uint64_t& Total);
    VkResult ReadTimestamp(NativeDevice const& Native, uint64_t& Ticks);
}
