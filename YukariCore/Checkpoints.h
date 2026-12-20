/*
 * PROJECT:    Yukari
 * FILE:       Checkpoints.h
 * PURPOSE:    Bounded GPU continuation layout shared by CS4 and GS4
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "YukariCore.h"
#include <cstring>
#include <memory>

namespace Yukari
{
    // The descriptor occupies the original prefix. A private suffix holds
    // one PC, one reduction operand, and live values per invocation, then
    // one bank per workgroup. Publish by native copy, never by evaluating
    // the shader on the host. Only poll terminal status and copy the final
    // descriptor back. Additional passes are inert for retired invocations.
    class Checkpoints
    {
    private:
        std::unique_ptr<uint8_t[]> Initial;
        uint32_t First = 0;
        uint32_t Lanes = 0;

    public:
        static constexpr uint32_t Interval = 32;
        static constexpr uint32_t Limit = 65536;

        VkResult Prepare(VkPipeline_T const& Pipeline,
            ComputeBindings const& Bindings, StorageSpan& Output,
            DispatchInfo& Grid)
        {
            if (!Pipeline.CheckpointWords)
            {
                return VK_SUCCESS;
            }
            auto Threads = Pipeline.LocalSizeX * Pipeline.LocalSizeY *
                Pipeline.LocalSizeZ;
            auto Groups = static_cast<uint64_t>(Grid.Groups[0]) *
                Grid.Groups[1] * Grid.Groups[2];
            auto Words = Pipeline.CheckpointWords +
                Pipeline.PrivateWords * static_cast<uint64_t>(Threads);
            if (!Groups || !Threads || !Output.Data || Output.Bytes % 4 ||
                Output.Bytes >= MaxStorageBytes ||
                Groups > (MaxStorageBytes - Output.Bytes) / 4 / Words)
            {
                return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
            auto Size = Output.Bytes +
                static_cast<uint32_t>(Groups * Words * 4);
            this->Initial.reset(new (std::nothrow) uint8_t[Size]());
            if (!this->Initial)
            {
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            ::memcpy(this->Initial.get(), Output.Data, Output.Bytes);
            this->First = Output.Bytes / 4;
            this->Lanes = static_cast<uint32_t>(Groups * Threads);
            auto Data = Grid.Scalars.Words;
            Data[20] = Bindings.Base.X;
            Data[21] = Bindings.Base.Y;
            Data[22] = Bindings.Base.Z;
            Data[24] = this->First;
            Data[25] = this->Lanes;
            Output.Data = this->Initial.get();
            Output.Bytes = Size;
            Trace("Checkpoint lanes=%u words=%llu descriptor=%u bytes=%u",
                this->Lanes, Words, this->First * 4, Size);
            return VK_SUCCESS;
        }

        VkResult Poll(void const* Mapping, uint32_t Width,
            uint32_t Pitch, uint32_t Pass) const
        {
            auto Data = static_cast<uint8_t const*>(Mapping);
            bool Active = false;
            for (uint32_t I = this->First; I < this->First + this->Lanes;)
            {
                auto Row = reinterpret_cast<uint32_t const*>(
                    Data + (I / Width) * Pitch);
                for (auto K = I % Width; K < Width &&
                    I < this->First + this->Lanes; ++K, ++I)
                {
                    if (Row[K] == 0xfffffffeu)
                    {
                        Trace("Divergent checkpoint reduction");
                        return VK_ERROR_DEVICE_LOST;
                    }
                    Active |= Row[K] != UINT32_MAX;
                }
            }
            if (Active && Pass >= Limit)
            {
                Trace("Checkpoint pass limit exceeded");
                return VK_ERROR_DEVICE_LOST;
            }
            if (!Active)
            {
                Trace("Checkpoint retired lanes=%u passes=%u", this->Lanes,
                    Pass);
            }
            return Active ? VK_NOT_READY : VK_SUCCESS;
        }
    };
}
