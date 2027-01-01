/*
 * PROJECT:    Yukari
 * FILE:       ComputeScratch.h
 * PURPOSE:    Device-local native objects for compute submission and creation
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include <d3dcommon.h>
#include <wrl/client.h>
#include <cstdint>

namespace Yukari
{
    using Microsoft::WRL::ComPtr;

    // A device fixes its backend and compute mode at creation. Only the
    // submission owner can reuse a target, after its bindings are cleared
    // and the copy out of it has been enqueued on the same context.
    struct ComputeTarget
    {
        uint32_t Bytes = 0;
        uint32_t Lanes = 0;
        bool Resident = false;
        bool Flag = false;
        ComPtr<IUnknown> Resource;
        ComPtr<IUnknown> Write;
        ComPtr<IUnknown> Read;
        ComPtr<IUnknown> Staging;
        ComPtr<IUnknown> Stream;
    };

    struct ComputeScratch
    {
        // Cache single outputs only. Never share storage across simultaneous
        // UAVs, rollback windows, or a checkpoint and its snapshot.
        ComputeTarget Outputs[8];
        uint32_t Next = 0;
        ComputeTarget Expanded;
        ComPtr<IUnknown> Grid;
        ComPtr<IUnknown> Push;
        ComPtr<IUnknown> Seed[3];
        ComPtr<IUnknown> Collect[3];
        ComPtr<IUnknown> Stream[3];

        ComputeTarget* Select(
            uint32_t Bytes,
            uint32_t Lanes,
            bool Resident,
            bool Flag)
        {
            constexpr uint32_t Limit = 16u * 1024 * 1024;
            if (Bytes > Limit)
            {
                return nullptr;
            }
            for (auto& Item : this->Outputs)
            {
                if (Item.Bytes == Bytes &&
                    Item.Lanes == Lanes &&
                    Item.Resident == Resident &&
                    Item.Flag == Flag)
                {
                    return &Item;
                }
            }
            auto& Slot = this->Outputs[this->Next];
            this->Next = (this->Next + 1) % ARRAYSIZE(this->Outputs);
            Slot = {};
            Slot.Bytes = Bytes;
            Slot.Lanes = Lanes;
            Slot.Resident = Resident;
            Slot.Flag = Flag;
            return &Slot;
        }
    };

    // Reuse only after a successful lookup or compilation and reflection
    // for this particular pipeline. Protected by the device creation gate.
    class ComputePrograms
    {
    private:
        struct Entry
        {
            ComPtr<ID3DBlob> Code;
            ComPtr<IUnknown> Object;
        };

        Entry m_Entries[32];
        uint32_t m_Next = 0;

    public:
        template<
            typename Shader,
            typename Create>
        HRESULT Acquire(
            ID3DBlob* Code,
            ComPtr<Shader>& Object,
            Create const& Make)
        {
            for (auto const& Item : this->m_Entries)
            {
                if (Item.Code.Get() == Code)
                {
                    Object = static_cast<Shader*>(Item.Object.Get());
                    return S_OK;
                }
            }
            auto Status = Make(Object.GetAddressOf());
            if (SUCCEEDED(Status) && Code->GetBufferSize() <= 256u * 1024)
            {
                auto& Item = this->m_Entries[this->m_Next];
                Item.Code = Code;
                Item.Object = Object;
                this->m_Next = (this->m_Next + 1) % ARRAYSIZE(this->m_Entries);
            }
            return Status;
        }
    };
}
