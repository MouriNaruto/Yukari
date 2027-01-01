/*
 * PROJECT:    Yukari
 * FILE:       Commands.cpp
 * PURPOSE:    Vulkan command recording, inheritance and ordered execution
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include "AttachmentViews.h"
#include "DrawBatch.h"
#include "PrimitiveList.h"
#include "Queries.h"
#include <bit>
#include <cstring>

struct VkCommandPool_T
{
    VkAllocationCallbacks Callbacks = {};
    VkDevice Device = nullptr;
    VkCommandBuffer First = nullptr;

    VkAllocationCallbacks const* Allocator() const
    {
        return this->Callbacks.pfnAllocation ? &this->Callbacks : nullptr;
    }
};

enum class CommandType
{
    Dispatch,
    Transfer,
    ImageCopy,
    TextureCopy,
    Blit,
    Clear,
    Draw,
    Transition,
    SetEvent,
    ResetEvent,
    ViewCopy,
    Resolve,
    Barrier,
    Execute,
    AttachmentClear,
    WaitEvent,
    Query
};

// One non-owning link per execution site. A secondary can be referenced by
// several primaries in different pools. Detach links before either end dies.
struct Invocation
{
    VkCommandBuffer Target = nullptr;
    Invocation** Previous = nullptr;
    Invocation* Next = nullptr;
    VkFramebuffer_T* Frame = nullptr;
    VkRenderPass_T::Phase Phase;
    VkRect2D Area = {};

    void Detach()
    {
        if (this->Target)
        {
            *this->Previous = this->Next;
            if (this->Next)
            {
                this->Next->Previous = this->Previous;
            }
            this->Target = nullptr;
        }
    }
};

struct RecordedCommand
{
    CommandType Type = CommandType::Barrier;
    VkPipelineStageFlags Dependency = 0;
    RecordedCommand* Next = nullptr;
    VkPipeline_T* Pipeline = nullptr;
    VkBuffer_T* Indirect = nullptr;
    uint32_t Offset = 0;
    uint32_t X = 0;
    uint32_t Y = 0;
    uint32_t Z = 0;
    Yukari::Transfer Transfer;
    VkEvent Event = VK_NULL_HANDLE;
    VkImage_T* Image = nullptr;
    VkImage_T* Peer = nullptr;
    VkImageLayout Old = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageLayout Layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageLayout OldStencil = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageLayout StencilLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageAspectFlags Aspects = 0;
    VkClearValue Clear = {};
    VkRect2D Area = {};
    uint32_t Slice = UINT32_MAX;

    // After unbinding a local result, the immediate context orders its
    // copies and consumers. Stop at host transfers, indirect parameters,
    // other stages and every command that can signal or suspend a queue.
    RecordedCommand* LocalDependencies(bool* Chain = nullptr)
    {
        auto Tail = this;
        VkPipelineStageFlags Stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
            VK_PIPELINE_STAGE_TRANSFER_BIT;
        while (Tail->Next && Tail->Next->Type == CommandType::Barrier)
        {
            Tail = Tail->Next;
            Stages &= Tail->Dependency;
        }
        auto NextCommand = Tail->Next;
        bool Dispatch = NextCommand &&
            NextCommand->Type == CommandType::Dispatch &&
            !NextCommand->Indirect;
        if (Chain)
        {
            // Residency is useful even when a barrier still needs a wait.
            *Chain = Dispatch;
        }
        if (Dispatch && (Stages & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT))
        {
            return Tail;
        }
        if (NextCommand &&
            this->Type == CommandType::Dispatch &&
            (Stages & VK_PIPELINE_STAGE_TRANSFER_BIT) &&
            NextCommand->Type == CommandType::Transfer &&
            NextCommand->Transfer.Source &&
            !NextCommand->Transfer.Source->HostVisible &&
            !NextCommand->Transfer.Destination->HostVisible)
        {
            return Tail;
        }
        return this;
    }

    // A framebuffer can render a subset of an array view. Its implicit
    // transitions cover only those layers. At a subsequent explicit read
    // dependency the native RTVs are idle and their textures can be used
    // as one SRV. Accept untouched attachment siblings in the barrier's
    // range, but not undefined, transfer or unrelated writable layouts.
    bool AcquireReadLayers() const
    {
        auto Attachment = this->Image->Depth() ?
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL :
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        uint32_t Ready = 0;
        for (uint32_t I = 0; I < this->Y; ++I)
        {
            auto Layer = this->Image->Layer(I);
            if (Layer->Matches(this->X, this->Layout, this->Aspects))
            {
                ++Ready;
            }
            else if (!Layer->Matches(this->X, Attachment, this->Aspects))
            {
                return false;
            }
        }
        if (!Ready)
        {
            return false;
        }
        for (uint32_t I = 0; I < this->Y; ++I)
        {
            this->Image->Layer(I)->SetLayout(
                this->X,
                this->Layout,
                this->Aspects);
        }
        Yukari::Trace("Attachment read mip=%u layers=%u ready=%u",
            this->X, this->Y, Ready);
        return true;
    }
};

enum class CommandState
{
    Initial,
    Recording,
    Executable,
    Invalid
};

struct VkCommandBuffer_T
{
    VK_LOADER_DATA Dispatch = {};
    VkCommandPool_T* Pool = nullptr;
    VkCommandBuffer Next = nullptr;
    VkCommandBuffer Previous = nullptr;
    VkPipeline_T* Pipeline = nullptr;
    RecordedCommand* First = nullptr;
    RecordedCommand* Last = nullptr;
    CommandState State = CommandState::Initial;
    VkResult Status = VK_SUCCESS;
    bool Secondary = false;
    bool Simultaneous = false;
    bool OneTime = false;
    bool SecondaryPass = false;
    Invocation* Callers = nullptr;
    VkRenderPass_T::Phase Inherited;
    Yukari::ComputeState Compute;
    Yukari::GraphicsState Graphics;
    VkRenderPass_T const* Render = nullptr;
    VkFramebuffer_T* BoundFrames = nullptr;
    std::unique_ptr<VkClearValue[]> Clears;

    RecordedCommand* Append(CommandType Type, size_t ExtraBytes = 0)
    {
        if (this->Status != VK_SUCCESS)
        {
            return nullptr;
        }
        if (this->State != CommandState::Recording)
        {
            this->Status = VK_ERROR_INITIALIZATION_FAILED;
            return nullptr;
        }
        auto Item = Yukari::Allocate<RecordedCommand>(
            this->Pool->Allocator(),
            VK_SYSTEM_ALLOCATION_SCOPE_OBJECT,
            ExtraBytes);
        if (!Item)
        {
            this->Status = VK_ERROR_OUT_OF_HOST_MEMORY;
            return nullptr;
        }
        Item->Type = Type;
        if (this->Last)
        {
            this->Last->Next = Item;
        }
        else
        {
            this->First = Item;
        }
        this->Last = Item;
        return Item;
    }

    void Transition(
        VkImage_T* Image,
        VkImageLayout Old,
        VkImageLayout Layout,
        uint32_t Level,
        VkImageAspectFlags Aspects)
    {
        if (auto Item = this->Append(CommandType::Transition))
        {
            Item->Image = Image;
            Item->X = Level;
            Item->Old = Old;
            Item->Layout = Layout;
            Item->Aspects = Aspects;
        }
    }

    void TransitionAttachment(
        VkImage_T* Image,
        uint32_t Level,
        VkImageLayout Old,
        VkImageLayout Layout,
        VkImageLayout OldStencil,
        VkImageLayout StencilLayout)
    {
        auto Aspect = Image->Depth() ? VK_IMAGE_ASPECT_DEPTH_BIT :
            VK_IMAGE_ASPECT_COLOR_BIT;
        this->Transition(Image, Old, Layout, Level, Aspect);
        if (Image->Stencil())
        {
            this->Transition(Image, OldStencil, StencilLayout, Level,
                VK_IMAGE_ASPECT_STENCIL_BIT);
        }
    }

    Yukari::Transfer* Write(
        VkBuffer_T* Destination,
        VkDeviceSize Offset,
        VkDeviceSize Bytes,
        void const* Update = nullptr)
    {
        if (!Destination || Destination->Device != this->Pool->Device ||
            !(Destination->Usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT) ||
            !Destination->Contains(Offset, Bytes))
        {
            this->Status = VK_ERROR_FEATURE_NOT_PRESENT;
            return nullptr;
        }
        size_t ExtraBytes = Update ? static_cast<size_t>(Bytes) : 0;
        auto Item = this->Append(CommandType::Transfer, ExtraBytes);
        if (!Item)
        {
            return nullptr;
        }
        Item->Transfer.Destination = Destination->Memory;
        Item->Transfer.DestinationOffset = Destination->Offset +
            static_cast<uint32_t>(Offset);
        Item->Transfer.Bytes = static_cast<uint32_t>(Bytes);
        if (Update)
        {
            void* Storage = Item + 1;
            ::memcpy(Storage, Update, ExtraBytes);
            Item->Transfer.Update = Storage;
        }
        return &Item->Transfer;
    }

    void InvalidateCallers()
    {
        while (this->Callers)
        {
            this->Callers->Detach();
        }
    }

    void ReleaseCommands()
    {
        if (this->Secondary)
        {
            std::lock_guard<std::mutex> Lock(this->Pool->Device->CommandMutex);
            this->InvalidateCallers();
        }
        while (this->First)
        {
            RecordedCommand* Item = this->First;
            this->First = Item->Next;
            if (Item->Type == CommandType::Execute)
            {
                auto Device = this->Pool->Device;
                std::lock_guard<std::mutex> Lock(Device->CommandMutex);
                reinterpret_cast<Invocation*>(Item + 1)->Detach();
            }
            Yukari::Free(Item, this->Pool->Allocator());
        }
        this->Last = nullptr;
        while (this->BoundFrames)
        {
            auto Frame = this->BoundFrames;
            this->BoundFrames = Frame->Next;
            Yukari::Free(Frame, this->Pool->Allocator());
        }
    }

    void Reset()
    {
        this->ReleaseCommands();
        this->Pipeline = nullptr;
        this->Compute = {};
        this->Graphics = {};
        this->Render = nullptr;
        this->SecondaryPass = false;
        this->Clears.reset();
        this->Status = VK_SUCCESS;
        this->State = CommandState::Initial;
    }
};

static_assert(offsetof(VkCommandBuffer_T, Dispatch) == 0);

VKAPI_ATTR VkResult VKAPI_CALL vkCreateCommandPool(
    VkDevice device,
    VkCommandPoolCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkCommandPool* pCommandPool)
{
    *pCommandPool = VK_NULL_HANDLE;
    if (pCreateInfo->queueFamilyIndex || (pCreateInfo->flags &
        ~(VK_COMMAND_POOL_CREATE_TRANSIENT_BIT |
            VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT)))
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    auto Pool = Yukari::Allocate<VkCommandPool_T>(pAllocator);
    if (!Pool)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Pool->Device = device;
    if (pAllocator)
    {
        Pool->Callbacks = *pAllocator;
    }
    *pCommandPool = Yukari::ToHandle<VkCommandPool>(Pool);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkFreeCommandBuffers(
    VkDevice device,
    VkCommandPool commandPool,
    uint32_t commandBufferCount,
    VkCommandBuffer const* pCommandBuffers)
{
    UNREFERENCED_PARAMETER(device);
    auto Pool = Yukari::FromHandle<VkCommandPool_T>(commandPool);
    for (uint32_t Index = 0; Index < commandBufferCount; ++Index)
    {
        VkCommandBuffer Buffer = pCommandBuffers[Index];
        if (!Buffer)
        {
            continue;
        }
        if (Buffer->Previous)
        {
            Buffer->Previous->Next = Buffer->Next;
        }
        else
        {
            Pool->First = Buffer->Next;
        }
        if (Buffer->Next)
        {
            Buffer->Next->Previous = Buffer->Previous;
        }
        Buffer->Reset();
        Yukari::Free(Buffer, Pool->Allocator());
    }
}

VKAPI_ATTR void VKAPI_CALL vkDestroyCommandPool(
    VkDevice device,
    VkCommandPool commandPool,
    VkAllocationCallbacks const* pAllocator)
{
    auto Pool = Yukari::FromHandle<VkCommandPool_T>(commandPool);
    if (Pool)
    {
        while (Pool->First)
        {
            ::vkFreeCommandBuffers(device, commandPool, 1, &Pool->First);
        }
        Yukari::Free(Pool, pAllocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandPool(
    VkDevice device,
    VkCommandPool commandPool,
    VkCommandPoolResetFlags flags)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(flags);
    auto Pool = Yukari::FromHandle<VkCommandPool_T>(commandPool);
    for (VkCommandBuffer Buffer = Pool->First; Buffer; Buffer = Buffer->Next)
    {
        Buffer->Reset();
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateCommandBuffers(
    VkDevice device,
    VkCommandBufferAllocateInfo const* pAllocateInfo,
    VkCommandBuffer* pCommandBuffers)
{
    uint32_t Count = pAllocateInfo->commandBufferCount;
    auto Pool = Yukari::FromHandle<VkCommandPool_T>(
        pAllocateInfo->commandPool);
    for (uint32_t Index = 0; Index < Count; ++Index)
    {
        pCommandBuffers[Index] = VK_NULL_HANDLE;
    }
    bool Secondary = pAllocateInfo->level == VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    if (!Secondary && pAllocateInfo->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    if (Secondary)
    {
        Yukari::Trace("Allocate secondary count=%u", Count);
    }
    for (uint32_t Index = 0; Index < Count; ++Index)
    {
        VkCommandBuffer Buffer = Yukari::Allocate<VkCommandBuffer_T>(
            Pool->Allocator());
        if (!Buffer)
        {
            ::vkFreeCommandBuffers(
                device,
                pAllocateInfo->commandPool,
                Index,
                pCommandBuffers);
            for (uint32_t Created = 0; Created < Index; ++Created)
            {
                pCommandBuffers[Created] = VK_NULL_HANDLE;
            }
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        ::set_loader_magic_value(Buffer);
        Buffer->Pool = Pool;
        Buffer->Secondary = Secondary;
        Buffer->Next = Pool->First;
        if (Pool->First)
        {
            Pool->First->Previous = Buffer;
        }
        Pool->First = Buffer;
        pCommandBuffers[Index] = Buffer;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandBuffer(
    VkCommandBuffer commandBuffer,
    VkCommandBufferResetFlags flags)
{
    UNREFERENCED_PARAMETER(flags);
    commandBuffer->Reset();
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkBeginCommandBuffer(
    VkCommandBuffer commandBuffer,
    VkCommandBufferBeginInfo const* pBeginInfo)
{
    commandBuffer->Reset();
    auto Flags = pBeginInfo->flags;
    commandBuffer->OneTime =
        (Flags & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) != 0;
    commandBuffer->Simultaneous =
        (Flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT) != 0;
    if (commandBuffer->Secondary &&
        (Flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT))
    {
        auto Info = pBeginInfo->pInheritanceInfo;
        auto Pass = Info ? Yukari::FromHandle<VkRenderPass_T>(
            Info->renderPass) : nullptr;
        if (!Pass || Info->subpass >= Pass->PhaseCount ||
            Info->occlusionQueryEnable)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        // The framebuffer is optional. Both it and the effective render
        // area come from the invocation, not the inheritance hint.
        commandBuffer->Inherited = Pass->Phases[Info->subpass];
        commandBuffer->Graphics.Pass = &commandBuffer->Inherited;
        Yukari::Trace("Secondary subpass=%u framebuffer=%u", Info->subpass,
            Info->framebuffer ? 1u : 0u);
    }
    commandBuffer->State = CommandState::Recording;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEndCommandBuffer(
    VkCommandBuffer commandBuffer)
{
    if (commandBuffer->Status != VK_SUCCESS)
    {
        Yukari::Trace("Command recording rejected: %d", commandBuffer->Status);
    }
    commandBuffer->State = commandBuffer->Status == VK_SUCCESS ?
        CommandState::Executable : CommandState::Invalid;
    return commandBuffer->Status;
}

uint32_t Yukari::QueryViews(VkCommandBuffer Commands)
{
    auto Pass = Commands->Graphics.Pass;
    return Pass && Pass->ViewMask ? std::popcount(Pass->ViewMask) : 1u;
}

Yukari::QueryCommand* Yukari::RecordQuery(VkCommandBuffer Commands)
{
    auto Item = Commands->Append(CommandType::Query, sizeof(QueryCommand));
    return Item ? ::new (Item + 1) QueryCommand{} : nullptr;
}

VKAPI_ATTR void VKAPI_CALL vkCmdExecuteCommands(
    VkCommandBuffer commandBuffer,
    uint32_t commandBufferCount,
    VkCommandBuffer const* pCommandBuffers)
{
    auto& State = commandBuffer->Graphics;
    auto Device = commandBuffer->Pool->Device;
    for (uint32_t N = 0; N < commandBufferCount; ++N)
    {
        auto Child = pCommandBuffers[N];
        if (commandBuffer->Secondary || !Child || !Child->Secondary ||
            Child->Pool->Device != Device ||
            Child->State != CommandState::Executable ||
            (Child->Graphics.Pass != nullptr) != (State.Pass != nullptr) ||
            (State.Pass && (!commandBuffer->SecondaryPass ||
                State.Pass->Index != Child->Inherited.Index ||
                State.Pass->ViewMask != Child->Inherited.ViewMask)))
        {
            commandBuffer->Status = VK_ERROR_INITIALIZATION_FAILED;
            return;
        }
        auto Item = commandBuffer->Append(CommandType::Execute,
            sizeof(Invocation));
        if (!Item)
        {
            return;
        }
        auto Call = ::new (Item + 1) Invocation();
        if (State.Pass)
        {
            Call->Frame = State.Frame;
            Call->Phase = *State.Pass;
            Call->Area = State.Area;
        }
        std::lock_guard<std::mutex> Lock(Device->CommandMutex);
        if (!Child->Simultaneous)
        {
            Child->InvalidateCallers();
        }
        Call->Target = Child;
        Call->Previous = &Child->Callers;
        Call->Next = Child->Callers;
        if (Call->Next)
        {
            Call->Next->Previous = &Call->Next;
        }
        Child->Callers = Call;
    }
    // Executing secondaries preserves the render pass, not bindings or
    // dynamic state. Each child starts with its own independent state.
    auto Pass = State.Pass;
    auto Frame = State.Frame;
    auto Area = State.Area;
    State = {};
    State.Pass = Pass;
    State.Frame = Frame;
    State.Area = Area;
    commandBuffer->Compute = {};
    commandBuffer->Pipeline = nullptr;
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(
    VkCommandBuffer commandBuffer,
    VkPipelineBindPoint pipelineBindPoint,
    VkPipeline pipeline)
{
    if (pipelineBindPoint == VK_PIPELINE_BIND_POINT_GRAPHICS)
    {
        auto& State = commandBuffer->Graphics;
        State.Pipeline = Yukari::FromHandle<VkPipeline_T>(pipeline);
        if (State.Pipeline && !State.Pipeline->DynamicPolygonMode)
        {
            State.PolygonMode = VK_POLYGON_MODE_MAX_ENUM;
        }
        return;
    }
    if (pipelineBindPoint != VK_PIPELINE_BIND_POINT_COMPUTE)
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    commandBuffer->Pipeline = Yukari::FromHandle<VkPipeline_T>(pipeline);
}

static void RecordDispatch(
    VkCommandBuffer commandBuffer,
    Yukari::DispatchOrigin const& Base,
    uint32_t groupCountX,
    uint32_t groupCountY,
    uint32_t groupCountZ,
    VkBuffer_T* Indirect = nullptr,
    uint32_t Offset = 0)
{
    if (commandBuffer->Status != VK_SUCCESS)
    {
        return;
    }
    if (commandBuffer->State != CommandState::Recording ||
        !commandBuffer->Pipeline ||
        ((Base.X || Base.Y || Base.Z) &&
            !commandBuffer->Pipeline->DispatchBase) ||
        Base.X >= Yukari::MaxGroupCountX || Base.Y >= Yukari::MaxGroupCountY ||
        Base.Z >= Yukari::MaxGroupCountZ ||
        groupCountX > Yukari::MaxGroupCountX - Base.X ||
        groupCountY > Yukari::MaxGroupCountY - Base.Y ||
        groupCountZ > Yukari::MaxGroupCountZ - Base.Z)
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    if (!Indirect && (!groupCountX || !groupCountY || !groupCountZ))
    {
        Yukari::Trace("Empty dispatch groups=%u,%u,%u", groupCountX,
            groupCountY, groupCountZ);
        return;
    }
    auto Item = commandBuffer->Append(CommandType::Dispatch,
        sizeof(Yukari::ComputeState));
    if (Item)
    {
        Item->Pipeline = commandBuffer->Pipeline;
        auto State = ::new (Item + 1) Yukari::ComputeState(
            commandBuffer->Compute);
        State->Base = Base;
        Item->Indirect = Indirect;
        Item->Offset = Offset;
        Item->X = groupCountX;
        Item->Y = groupCountY;
        Item->Z = groupCountZ;
        if (!Indirect && Item->Pipeline->CaptureIndex != UINT32_MAX)
        {
            Yukari::Trace("Recorded compute capture=%u groups=%u,%u,%u",
                Item->Pipeline->CaptureIndex, groupCountX, groupCountY,
                groupCountZ);
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(
    VkCommandBuffer commandBuffer,
    uint32_t groupCountX,
    uint32_t groupCountY,
    uint32_t groupCountZ)
{
    ::RecordDispatch(commandBuffer, {}, groupCountX, groupCountY, groupCountZ);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDispatchIndirect(
    VkCommandBuffer commandBuffer,
    VkBuffer buffer,
    VkDeviceSize offset)
{
    auto Arguments = Yukari::FromHandle<VkBuffer_T>(buffer);
    if (commandBuffer->Status != VK_SUCCESS)
    {
        return;
    }
    if (!Arguments || Arguments->Device != commandBuffer->Pool->Device ||
        !(Arguments->Usage & VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT) ||
        offset % 4 ||
        !Arguments->Contains(offset, sizeof(VkDispatchIndirectCommand)))
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    ::RecordDispatch(commandBuffer, {}, 0, 0, 0, Arguments,
        static_cast<uint32_t>(offset));
}

VKAPI_ATTR void VKAPI_CALL vkCmdDispatchBase(
    VkCommandBuffer commandBuffer,
    uint32_t baseGroupX,
    uint32_t baseGroupY,
    uint32_t baseGroupZ,
    uint32_t groupCountX,
    uint32_t groupCountY,
    uint32_t groupCountZ)
{
    ::RecordDispatch(commandBuffer, { baseGroupX, baseGroupY, baseGroupZ },
        groupCountX, groupCountY, groupCountZ);
    Yukari::Trace("vkCmdDispatchBase origin=%u,%u,%u", baseGroupX,
        baseGroupY, baseGroupZ);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetDeviceMask(
    VkCommandBuffer commandBuffer,
    uint32_t deviceMask)
{
    // Every command in this group executes on the same single adapter.
    if (deviceMask != 1 || commandBuffer->State != CommandState::Recording)
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    Yukari::Trace("vkCmdSetDeviceMask mask=%u", deviceMask);
}

VKAPI_ATTR void VKAPI_CALL vkTrimCommandPool(
    VkDevice device,
    VkCommandPool commandPool,
    VkCommandPoolTrimFlags flags)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(flags);
    auto Pool = Yukari::FromHandle<VkCommandPool_T>(commandPool);
    // Reset/free release their own storage. Invalid one-time buffers are
    // the only other source of reclaimable commands on a synchronous queue.
    for (auto Buffer = Pool->First; Buffer; Buffer = Buffer->Next)
    {
        if (Buffer->State == CommandState::Invalid)
        {
            Buffer->ReleaseCommands();
        }
    }
    Yukari::Trace("vkTrimCommandPool");
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyBuffer(
    VkCommandBuffer commandBuffer,
    VkBuffer srcBuffer,
    VkBuffer dstBuffer,
    uint32_t regionCount,
    VkBufferCopy const* pRegions)
{
    if (commandBuffer->Status != VK_SUCCESS)
    {
        return;
    }
    auto Source = Yukari::FromHandle<VkBuffer_T>(srcBuffer);
    auto Destination = Yukari::FromHandle<VkBuffer_T>(dstBuffer);
    if (!Source || Source->Device != commandBuffer->Pool->Device ||
        !(Source->Usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) ||
        !regionCount || !pRegions)
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    for (uint32_t Index = 0; Index < regionCount; ++Index)
    {
        VkBufferCopy const& Region = pRegions[Index];
        if (!Source->Contains(Region.srcOffset, Region.size))
        {
            commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
            return;
        }
        auto Transfer = commandBuffer->Write(
            Destination,
            Region.dstOffset,
            Region.size);
        if (!Transfer)
        {
            return;
        }
        Transfer->Source = Source->Memory;
        Transfer->SourceOffset = Source->Offset +
            static_cast<uint32_t>(Region.srcOffset);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdFillBuffer(
    VkCommandBuffer commandBuffer,
    VkBuffer dstBuffer,
    VkDeviceSize dstOffset,
    VkDeviceSize size,
    uint32_t data)
{
    if (commandBuffer->Status != VK_SUCCESS)
    {
        return;
    }
    auto Buffer = Yukari::FromHandle<VkBuffer_T>(dstBuffer);
    if (!Buffer || dstOffset >= Buffer->Size || dstOffset % 4 ||
        (size != VK_WHOLE_SIZE && size % 4))
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    if (size == VK_WHOLE_SIZE)
    {
        size = (Buffer->Size - dstOffset) / 4 * 4;
        if (!size)
        {
            return;
        }
    }
    auto Transfer = commandBuffer->Write(Buffer, dstOffset, size);
    if (Transfer)
    {
        Transfer->Pattern = data;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdUpdateBuffer(
    VkCommandBuffer commandBuffer,
    VkBuffer dstBuffer,
    VkDeviceSize dstOffset,
    VkDeviceSize dataSize,
    void const* pData)
{
    if (commandBuffer->Status != VK_SUCCESS)
    {
        return;
    }
    if (!pData || dstOffset % 4 || dataSize % 4 || dataSize > 65536)
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    commandBuffer->Write(
        Yukari::FromHandle<VkBuffer_T>(dstBuffer),
        dstOffset,
        dataSize,
        pData);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetEvent(
    VkCommandBuffer commandBuffer,
    VkEvent event,
    VkPipelineStageFlags stageMask)
{
    UNREFERENCED_PARAMETER(stageMask);
    if (auto Item = commandBuffer->Append(CommandType::SetEvent))
    {
        Item->Event = event;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdResetEvent(
    VkCommandBuffer commandBuffer,
    VkEvent event,
    VkPipelineStageFlags stageMask)
{
    UNREFERENCED_PARAMETER(stageMask);
    if (auto Item = commandBuffer->Append(CommandType::ResetEvent))
    {
        Item->Event = event;
    }
}

namespace
{
    bool Contains(VkRect2D Outer, VkRect2D Inner)
    {
        return Inner.extent.width && Inner.extent.height &&
            Inner.offset.x >= Outer.offset.x &&
            Inner.offset.y >= Outer.offset.y &&
            uint64_t(Inner.offset.x - Outer.offset.x) + Inner.extent.width <=
                Outer.extent.width &&
            uint64_t(Inner.offset.y - Outer.offset.y) + Inner.extent.height <=
                Outer.extent.height;
    }

    // A typed peer is live across subpasses. Import once on LOAD and
    // publish once on STORE. Layouts belong to the original image.
    void RecordLayer(VkCommandBuffer Commands, bool Begin,
        VkClearValue const* Clears, uint32_t Layer)
    {
        auto const& State = Commands->Graphics;
        auto const& Step = *State.Pass;
        if (Step.ViewMask && !(Step.ViewMask & (1u << Layer)))
        {
            return;
        }
        auto const& Use = Commands->Render->Use(Step.Index,
            Step.ViewMask ? Layer + 1 : 0);
        if (Begin && !Layer)
        {
            for (uint32_t Index = 0; Index < Step.InputCount; ++Index)
            {
                auto const& Input = Step.Inputs[Index];
                Yukari::Trace(
                    "Input reference subpass=%u index=%u attachment=%u "
                    "layout=%u aspects=%u feedback=%u",
                    Step.Index,
                    Index,
                    Input.attachment,
                    static_cast<uint32_t>(Input.layout),
                    Step.InputAspects[Index],
                    (Step.Feedback >> Index) & 1u);
            }
        }
        if (!Begin)
        {
            for (uint32_t I = 0; I <= Step.ColorCount; ++I)
            {
                bool Depth = I == Step.ColorCount;
                auto To = Depth ? Step.ResolveDepth : Step.Resolves[I];
                if (To.attachment == VK_ATTACHMENT_UNUSED ||
                    (Depth && !Step.ResolveAspects))
                {
                    continue;
                }
                auto From = Depth ? Step.Depth : Step.Ref(I);
                auto Item = Commands->Append(CommandType::Resolve,
                    sizeof(Yukari::TextureCopy));
                if (!Item)
                {
                    return;
                }
                auto const& A = State.Frame->At(From.attachment, Layer);
                auto const& B = State.Frame->At(To.attachment, Layer);
                Item->Old = A.Original ? VK_IMAGE_LAYOUT_UNDEFINED :
                    From.layout;
                Item->Layout = B.Original ? VK_IMAGE_LAYOUT_UNDEFINED :
                    To.layout;
                auto Copy = ::new (Item + 1) Yukari::TextureCopy();
                Copy->Source = A.Image;
                Copy->Target = B.Image;
                if (Depth)
                {
                    Item->OldStencil = Step.StencilLayouts[Yukari::ColorSlots];
                    Item->StencilLayout =
                        Step.StencilLayouts[Step.DepthResolve];
                    auto& Region = Copy->Region;
                    Region.srcSubresource.aspectMask = Step.ResolveAspects;
                    Region.dstSubresource.aspectMask = Step.ResolveAspects;
                }
                Copy->Region.srcSubresource.mipLevel = A.Level;
                Copy->Region.dstSubresource.mipLevel = B.Level;
                auto Origin = State.Area.offset;
                Copy->Region.srcOffset = { Origin.x, Origin.y, 0 };
                Copy->Region.dstOffset = Copy->Region.srcOffset;
                if (B.Image->Volume)
                {
                    Copy->Region.dstOffset.z = static_cast<int32_t>(B.Slice);
                }
                Copy->Region.extent = { State.Area.extent.width,
                    State.Area.extent.height, 1 };
            }
        }
        for (uint32_t I = 0; I < Step.FirstInput + Step.InputCount; ++I)
        {
            auto Bit = 1u << I;
            if (!((Begin ? Step.Active : Use.Last) & Bit))
            {
                continue;
            }
            auto Ref = Step.Ref(I);
            auto N = Ref.attachment;
            auto const& Target = State.Frame->At(N, Layer);
            auto const& Item = Commands->Render->Attachments[N];
            auto Image = Target.Original ? Target.Original : Target.Image;
            // All W slices share one mip layout. Transition it only once.
            auto const& Layout = Image->Volume ?
                Commands->Render->Use(Step.Index) : Use;
            auto First = Step.ViewMask ? std::countr_zero(Step.ViewMask) : 0;
            bool Change = !Image->Volume || Layer == uint32_t(First);
            if (Begin)
            {
                if (Change)
                {
                    Commands->TransitionAttachment(
                        Image,
                        Target.Level,
                        Layout.Previous[I],
                        Ref.layout,
                        Layout.PreviousStencil[I],
                        Step.StencilLayouts[I]);
                }
                if (!(Use.First & Bit))
                {
                    continue;
                }
                if (!Layer)
                {
                    Yukari::Trace(
                        "Attachment first use index=%u format=%u samples=%u "
                        "layout=%u load=%u store=%u stencil=%u,%u",
                        N,
                        static_cast<uint32_t>(Item.format),
                        static_cast<uint32_t>(Item.samples),
                        static_cast<uint32_t>(Ref.layout),
                        static_cast<uint32_t>(Item.loadOp),
                        static_cast<uint32_t>(Item.storeOp),
                        static_cast<uint32_t>(Item.stencilLoadOp),
                        static_cast<uint32_t>(Item.stencilStoreOp));
                }
            }
            // A partial render area must retain untouched peer texels
            // even when its load operation is CLEAR or DONT_CARE.
            auto Size = Image->Extent(Target.Level);
            bool Partial = State.Area.extent.width != Size.width ||
                State.Area.extent.height != Size.height;
            if (Target.Original && (Begin ?
                (Partial || Item.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) :
                Item.storeOp == VK_ATTACHMENT_STORE_OP_STORE))
            {
                if (auto Copy = Commands->Append(CommandType::ViewCopy))
                {
                    Copy->Image = Begin ? Image : Target.Image;
                    Copy->Peer = Begin ? Target.Image : Image;
                    Copy->X = Target.Level;
                }
            }
            if (!Begin)
            {
                if (Change && (Layout.Last & Bit))
                {
                    Commands->TransitionAttachment(
                        Image,
                        Target.Level,
                        Ref.layout,
                        Item.finalLayout,
                        Step.StencilLayouts[I],
                        Item.StencilFinal);
                }
            }
            else if (Item.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ||
                (Image->Stencil() &&
                    Item.stencilLoadOp == VK_ATTACHMENT_LOAD_OP_CLEAR))
            {
                if (auto Clear = Commands->Append(CommandType::Clear))
                {
                    Clear->Image = Target.Image;
                    Clear->X = Target.Level;
                    Clear->StencilLayout = Step.StencilLayouts[I];
                    Clear->Layout = Target.Original ?
                        VK_IMAGE_LAYOUT_UNDEFINED : Ref.layout;
                    if (Item.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR)
                    {
                        Clear->Aspects = Image->Depth() ?
                            VK_IMAGE_ASPECT_DEPTH_BIT :
                            VK_IMAGE_ASPECT_COLOR_BIT;
                    }
                    if (Image->Stencil() &&
                        Item.stencilLoadOp == VK_ATTACHMENT_LOAD_OP_CLEAR)
                    {
                        Clear->Aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
                    }
                    Clear->Area = State.Area;
                    Clear->Slice = Target.Slice;
                    Clear->Clear = Clears[N];
                }
            }
        }
    }

    void RecordPhase(VkCommandBuffer Commands, bool Begin,
        VkClearValue const* Clears = nullptr)
    {
        auto Count = Commands->Graphics.Frame->Layers;
        for (uint32_t I = 0; I < Count && Commands->Status == VK_SUCCESS; ++I)
        {
            RecordLayer(Commands, Begin, Clears, I);
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdBeginRenderPass(
    VkCommandBuffer commandBuffer,
    VkRenderPassBeginInfo const* pRenderPassBegin,
    VkSubpassContents contents)
{
    auto Pass = Yukari::FromHandle<VkRenderPass_T>(
        pRenderPassBegin->renderPass);
    auto Frame = Yukari::FromHandle<VkFramebuffer_T>(
        pRenderPassBegin->framebuffer);
    auto const& Area = pRenderPassBegin->renderArea;
    commandBuffer->SecondaryPass =
        contents == VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
    if (commandBuffer->Secondary || (!commandBuffer->SecondaryPass &&
        contents != VK_SUBPASS_CONTENTS_INLINE) ||
        Pass->Count != Frame->Count || Pass->ViewMask != Frame->ViewMask ||
        !::Contains({ {}, Frame->Size }, Area))
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    if (Frame->Requirements)
    {
        if (commandBuffer->Status != VK_SUCCESS)
        {
            return;
        }
        commandBuffer->Status = Frame->Bind(
            pRenderPassBegin->renderPass,
            pRenderPassBegin->pNext,
            commandBuffer->Pool->Allocator(),
            Frame);
        if (commandBuffer->Status != VK_SUCCESS)
        {
            return;
        }
        Frame->Next = commandBuffer->BoundFrames;
        commandBuffer->BoundFrames = Frame;
    }
    auto Values = pRenderPassBegin->pClearValues;
    for (uint32_t N = 0; N < Pass->Count; ++N)
    {
        if (Pass->Attachments[N].loadOp != VK_ATTACHMENT_LOAD_OP_CLEAR &&
            (!Frame->Targets[N].Image->Stencil() ||
                Pass->Attachments[N].stencilLoadOp !=
                    VK_ATTACHMENT_LOAD_OP_CLEAR))
        {
            continue;
        }
        if (!Values || N >= pRenderPassBegin->clearValueCount)
        {
            commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
            return;
        }
        if (Pass->PhaseCount > 1)
        {
            if (!commandBuffer->Clears)
            {
                commandBuffer->Clears.reset(
                    new (std::nothrow) VkClearValue[Pass->Count]);
                if (!commandBuffer->Clears)
                {
                    commandBuffer->Status = VK_ERROR_OUT_OF_HOST_MEMORY;
                    return;
                }
            }
            commandBuffer->Clears[N] = Values[N];
        }
    }
    commandBuffer->Render = Pass;
    commandBuffer->Graphics.Pass = Pass->Phases;
    commandBuffer->Graphics.Frame = Frame;
    commandBuffer->Graphics.Area = Area;
    ::RecordPhase(commandBuffer, true, Values);
}

VKAPI_ATTR void VKAPI_CALL vkCmdNextSubpass(
    VkCommandBuffer commandBuffer,
    VkSubpassContents contents)
{
    auto& State = commandBuffer->Graphics;
    commandBuffer->SecondaryPass =
        contents == VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
    if (!State.Pass || !commandBuffer->Render ||
        (!commandBuffer->SecondaryPass &&
            contents != VK_SUBPASS_CONTENTS_INLINE) ||
        State.Pass->Index + 1 >= commandBuffer->Render->PhaseCount)
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    ::RecordPhase(commandBuffer, false);
    ++State.Pass;
    ::RecordPhase(commandBuffer, true, commandBuffer->Clears.get());
    Yukari::Trace("Next subpass index=%u color=%u depth=%u",
        State.Pass->Index, State.Pass->Color.attachment,
        State.Pass->Depth.attachment);
}

VKAPI_ATTR void VKAPI_CALL vkCmdEndRenderPass(VkCommandBuffer commandBuffer)
{
    auto& State = commandBuffer->Graphics;
    if (!State.Pass || !commandBuffer->Render ||
        State.Pass->Index + 1 != commandBuffer->Render->PhaseCount)
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    ::RecordPhase(commandBuffer, false);
    // Even an attachment unused by every subpass transitions to its final
    // layout. It does not acquire a load, store, clear or resolve operation.
    auto Pass = commandBuffer->Render;
    for (uint32_t I = 0; I < Pass->Count; ++I)
    {
        if (Pass->AttachmentViews[I])
        {
            continue;
        }
        auto const& Info = Pass->Attachments[I];
        for (uint32_t Layer = 0; Layer < State.Frame->Layers; ++Layer)
        {
            auto& Target = State.Frame->At(I, Layer);
            if (!Target.Image || (Pass->ViewMask &&
                !(Pass->ViewMask & (1u << Layer))))
            {
                continue;
            }
            auto Image = Target.Original ? Target.Original : Target.Image;
            auto First = Pass->ViewMask ? std::countr_zero(Pass->ViewMask) : 0;
            if (!Image->Volume || Layer == uint32_t(First))
            {
                commandBuffer->TransitionAttachment(
                    Image,
                    Target.Level,
                    Info.initialLayout,
                    Info.finalLayout,
                    Info.StencilInitial,
                    Info.StencilFinal);
            }
        }
    }
    commandBuffer->Clears.reset();
    commandBuffer->Render = nullptr;
    State.Pass = nullptr;
    State.Frame = nullptr;
}

VKAPI_ATTR void VKAPI_CALL vkCmdBeginRenderPass2KHR(
    VkCommandBuffer commandBuffer,
    VkRenderPassBeginInfo const* pRenderPassBegin,
    VkSubpassBeginInfo const* pSubpassBeginInfo)
{
    ::vkCmdBeginRenderPass(commandBuffer, pRenderPassBegin,
        pSubpassBeginInfo->contents);
}

VKAPI_ATTR void VKAPI_CALL vkCmdNextSubpass2KHR(
    VkCommandBuffer commandBuffer,
    VkSubpassBeginInfo const* pSubpassBeginInfo,
    VkSubpassEndInfo const* pSubpassEndInfo)
{
    UNREFERENCED_PARAMETER(pSubpassEndInfo);
    ::vkCmdNextSubpass(commandBuffer, pSubpassBeginInfo->contents);
}

VKAPI_ATTR void VKAPI_CALL vkCmdEndRenderPass2KHR(
    VkCommandBuffer commandBuffer,
    VkSubpassEndInfo const* pSubpassEndInfo)
{
    UNREFERENCED_PARAMETER(pSubpassEndInfo);
    ::vkCmdEndRenderPass(commandBuffer);
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets(
    VkCommandBuffer commandBuffer,
    VkPipelineBindPoint pipelineBindPoint,
    VkPipelineLayout layout,
    uint32_t firstSet,
    uint32_t descriptorSetCount,
    VkDescriptorSet const* pDescriptorSets,
    uint32_t dynamicOffsetCount,
    uint32_t const* pDynamicOffsets)
{
    UNREFERENCED_PARAMETER(layout);
    if (firstSet >= Yukari::SetCount ||
        (dynamicOffsetCount && !pDynamicOffsets) ||
        descriptorSetCount > Yukari::SetCount - firstSet ||
        (pipelineBindPoint != VK_PIPELINE_BIND_POINT_GRAPHICS &&
            pipelineBindPoint != VK_PIPELINE_BIND_POINT_COMPUTE))
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    auto Sets = pipelineBindPoint == VK_PIPELINE_BIND_POINT_COMPUTE ?
        commandBuffer->Compute.Sets : commandBuffer->Graphics.Descriptors;
    auto Dynamic = pipelineBindPoint == VK_PIPELINE_BIND_POINT_COMPUTE ?
        commandBuffer->Compute.Dynamic : commandBuffer->Graphics.Dynamic;
    uint32_t Index = 0;
    for (uint32_t N = 0; N < descriptorSetCount; ++N)
    {
        uint32_t Slot = firstSet + N;
        auto Set = Yukari::FromHandle<VkDescriptorSet_T>(pDescriptorSets[N]);
        if (!Set)
        {
            commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
            return;
        }
        Sets[Slot] = Set;
        // Offsets follow increasing set, binding and then array element.
        // A partial bind leaves the other sets and their offsets intact.
        ::memset(Dynamic[Slot], 0, sizeof(Dynamic[Slot]));
        for (uint32_t K = 0; K < Set->Layout.Count; ++K)
        {
            auto const& Binding = Set->Layout.Bindings[K];
            auto Type = Binding.descriptorType;
            if (Type == Yukari::BufferType(Type))
            {
                continue;
            }
            for (uint32_t I = 0; I < Binding.descriptorCount; ++I)
            {
                auto Position = Set->Layout.DynamicBase[K] + I;
                if (Index >= dynamicOffsetCount ||
                    Position >= Yukari::DynamicSlots ||
                    (Type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC &&
                        pDynamicOffsets[Index] % 4))
                {
                    commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
                    return;
                }
                auto Offset = pDynamicOffsets[Index++];
                Dynamic[Slot][Position] = Offset;
                Yukari::Trace("Dynamic offset set=%u binding=%u element=%u "
                    "bytes=%u", Slot, Binding.binding, I, Offset);
            }
        }
    }
    if (Index != dynamicOffsetCount)
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindVertexBuffers(
    VkCommandBuffer commandBuffer,
    uint32_t firstBinding,
    uint32_t bindingCount,
    VkBuffer const* pBuffers,
    VkDeviceSize const* pOffsets)
{
    auto Slots = commandBuffer->Pool->Device->Native.Options.VertexInputs();
    if (firstBinding >= Slots || bindingCount > Slots - firstBinding)
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    auto& State = commandBuffer->Graphics;
    for (uint32_t N = 0; N < bindingCount; ++N)
    {
        auto Buffer = Yukari::FromHandle<VkBuffer_T>(pBuffers[N]);
        if (!Buffer || !Buffer->Contains(pOffsets[N], 1))
        {
            Yukari::Trace("Unsupported vertex binding=%u offset=%llu bytes=%u",
                firstBinding + N, pOffsets[N], Buffer ? Buffer->Size : 0);
            commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
            return;
        }
        State.Vertices[firstBinding + N] = Buffer;
        State.Offsets[firstBinding + N] = static_cast<uint32_t>(pOffsets[N]);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindIndexBuffer(
    VkCommandBuffer commandBuffer,
    VkBuffer buffer,
    VkDeviceSize offset,
    VkIndexType indexType)
{
    auto Buffer = Yukari::FromHandle<VkBuffer_T>(buffer);
    uint32_t Bytes = indexType == VK_INDEX_TYPE_UINT16 ? 2 : 4;
    if (!Buffer || !Buffer->Contains(offset, Bytes) ||
        (indexType != VK_INDEX_TYPE_UINT16 &&
            indexType != VK_INDEX_TYPE_UINT32))
    {
        Yukari::Trace("Unsupported index type=%u offset=%llu bytes=%u",
            indexType, offset, Buffer ? Buffer->Size : 0);
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    auto& State = commandBuffer->Graphics;
    State.Indices = Buffer;
    State.IndexOffset = static_cast<uint32_t>(offset);
    State.IndexBytes = Bytes;
}

VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(
    VkCommandBuffer commandBuffer,
    VkPipelineLayout layout,
    VkShaderStageFlags stageFlags,
    uint32_t offset,
    uint32_t size,
    void const* pValues)
{
    auto Layout = Yukari::FromHandle<VkPipelineLayout_T>(layout);
    if (!Layout || !size || !stageFlags || (offset | size) % 4 ||
        offset >= Yukari::PushBytes || size > Yukari::PushBytes - offset)
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    for (uint32_t Byte = offset; Byte < offset + size; Byte += 4)
    {
        if (Layout->Visibility[Byte / 4] != stageFlags)
        {
            commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
            return;
        }
    }
    if (stageFlags & VK_SHADER_STAGE_COMPUTE_BIT)
    {
        ::memcpy(commandBuffer->Compute.Push + offset, pValues, size);
    }
    if (stageFlags & VK_SHADER_STAGE_VERTEX_BIT)
    {
        ::memcpy(commandBuffer->Graphics.VertexPush + offset, pValues, size);
    }
    if (stageFlags & VK_SHADER_STAGE_FRAGMENT_BIT)
    {
        ::memcpy(commandBuffer->Graphics.FragmentPush + offset, pValues, size);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetViewport(
    VkCommandBuffer commandBuffer,
    uint32_t firstViewport,
    uint32_t viewportCount,
    VkViewport const* pViewports)
{
    if (firstViewport || viewportCount != 1)
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    commandBuffer->Graphics.Viewport = *pViewports;
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetScissor(
    VkCommandBuffer commandBuffer,
    uint32_t firstScissor,
    uint32_t scissorCount,
    VkRect2D const* pScissors)
{
    if (firstScissor || scissorCount != 1)
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    commandBuffer->Graphics.Scissor = *pScissors;
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetPolygonModeEXT(
    VkCommandBuffer commandBuffer,
    VkPolygonMode polygonMode)
{
    // Only solid fill is available without fillModeNonSolid. A static
    // pipeline always uses its own rasterizer, not this dynamic value.
    Yukari::Trace("vkCmdSetPolygonModeEXT mode=%u unenabled", polygonMode);
    if (commandBuffer->State != CommandState::Recording ||
        polygonMode != VK_POLYGON_MODE_FILL)
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    commandBuffer->Graphics.PolygonMode = polygonMode;
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetLineWidth(
    VkCommandBuffer commandBuffer,
    float lineWidth)
{
    commandBuffer->Graphics.LineWidth = lineWidth;
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBias(
    VkCommandBuffer commandBuffer,
    float depthBiasConstantFactor,
    float depthBiasClamp,
    float depthBiasSlopeFactor)
{
    auto& State = commandBuffer->Graphics;
    State.DepthBias[0] = depthBiasConstantFactor;
    State.DepthBias[1] = depthBiasClamp;
    State.DepthBias[2] = depthBiasSlopeFactor;
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBounds(
    VkCommandBuffer commandBuffer,
    float minDepthBounds,
    float maxDepthBounds)
{
    commandBuffer->Graphics.DepthBounds[0] = minDepthBounds;
    commandBuffer->Graphics.DepthBounds[1] = maxDepthBounds;
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetBlendConstants(
    VkCommandBuffer commandBuffer,
    float const blendConstants[4])
{
    auto& State = commandBuffer->Graphics;
    ::memcpy(State.Blend, blendConstants, sizeof(State.Blend));
}

namespace
{
    void SetFaces(uint32_t* Values, VkStencilFaceFlags Faces, uint32_t Value)
    {
        if (Faces & VK_STENCIL_FACE_FRONT_BIT)
        {
            Values[0] = Value;
        }
        if (Faces & VK_STENCIL_FACE_BACK_BIT)
        {
            Values[1] = Value;
        }
    }

    void ClearImage(
        VkCommandBuffer Commands,
        VkImage Handle,
        VkImageLayout Layout,
        VkClearValue Value,
        uint32_t Count,
        VkImageSubresourceRange const* Ranges)
    {
        auto Image = VkImage_T::Bound(Handle);
        for (uint32_t N = 0; N < Count; ++N)
        {
            auto const& Range = Ranges[N];
            auto First = Range.baseArrayLayer;
            auto Layers = Range.layerCount == VK_REMAINING_ARRAY_LAYERS ?
                Image->Layers - First : Range.layerCount;
            auto Base = Range.baseMipLevel;
            auto Levels = Range.levelCount == VK_REMAINING_MIP_LEVELS ?
                Image->Levels - Base : Range.levelCount;
            if (!(Image->UsageFor(Range.aspectMask) &
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
                (!Image->Target && !Image->SharedExponent()) ||
                Base >= Image->Levels || !Levels ||
                Levels > Image->Levels - Base || !Layers ||
                First >= Image->Layers || Layers > Image->Layers - First)
            {
                Commands->Status = VK_ERROR_FEATURE_NOT_PRESENT;
                return;
            }
            for (uint32_t Layer = 0; Layer < Layers; ++Layer)
            {
                for (uint32_t Mip = 0; Mip < Levels; ++Mip)
                {
                    auto Item = Commands->Append(CommandType::Clear);
                    if (!Item)
                    {
                        return;
                    }
                    Item->Image = Image->Layer(First + Layer);
                    Item->X = Base + Mip;
                    Item->Layout = Layout;
                    Item->Aspects = Range.aspectMask;
                    Item->Area.extent = Image->Extent(Base + Mip);
                    Item->Clear = Value;
                }
            }
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilCompareMask(
    VkCommandBuffer commandBuffer,
    VkStencilFaceFlags faceMask,
    uint32_t compareMask)
{
    ::SetFaces(commandBuffer->Graphics.CompareMask, faceMask, compareMask);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilWriteMask(
    VkCommandBuffer commandBuffer,
    VkStencilFaceFlags faceMask,
    uint32_t writeMask)
{
    ::SetFaces(commandBuffer->Graphics.WriteMask, faceMask, writeMask);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilReference(
    VkCommandBuffer commandBuffer,
    VkStencilFaceFlags faceMask,
    uint32_t reference)
{
    ::SetFaces(commandBuffer->Graphics.Reference, faceMask, reference);
}

VKAPI_ATTR void VKAPI_CALL vkCmdClearAttachments(
    VkCommandBuffer commandBuffer,
    uint32_t attachmentCount,
    VkClearAttachment const* pAttachments,
    uint32_t rectCount,
    VkClearRect const* pRects)
{
    auto const& State = commandBuffer->Graphics;
    if (!State.Pass || !rectCount ||
        (!State.Frame && !commandBuffer->Secondary))
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    for (uint32_t N = 0; N < attachmentCount; ++N)
    {
        auto const& Clear = pAttachments[N];
        bool Depth = (Clear.aspectMask & (VK_IMAGE_ASPECT_DEPTH_BIT |
            VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;
        if (!Depth && (Clear.colorAttachment >= State.Pass->ColorCount ||
            Clear.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT))
        {
            commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
            return;
        }
        auto Ref = Depth ? State.Pass->Depth :
            State.Pass->Ref(Clear.colorAttachment);
        // Vulkan ignores a clear of an unused subpass attachment.
        if (Ref.attachment == VK_ATTACHMENT_UNUSED)
        {
            continue;
        }
        for (uint32_t K = 0; K < rectCount; ++K)
        {
            auto const& Rect = pRects[K];
            auto Base = Rect.baseArrayLayer;
            auto Mask = State.Pass->ViewMask;
            if (Mask && (Base || Rect.layerCount != 1))
            {
                commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
                return;
            }
            if (commandBuffer->Secondary)
            {
                auto Item = commandBuffer->Append(CommandType::AttachmentClear);
                if (!Item)
                {
                    return;
                }
                Item->X = Depth ? Yukari::ColorSlots : Clear.colorAttachment;
                Item->Y = Base;
                Item->Z = Rect.layerCount;
                Item->Aspects = Clear.aspectMask;
                Item->Clear = Clear.clearValue;
                Item->Area = Rect.rect;
                continue;
            }
            if (Base >= State.Frame->Layers || !Rect.layerCount ||
                Rect.layerCount > State.Frame->Layers - Base ||
                !::Contains(State.Area, Rect.rect))
            {
                commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
                return;
            }
            auto Layers = Mask ? State.Frame->Layers : Rect.layerCount;
            for (uint32_t I = 0; I < Layers; ++I)
            {
                if (Mask && !(Mask & (1u << I)))
                {
                    continue;
                }
                auto Item = commandBuffer->Append(CommandType::Clear);
                if (!Item)
                {
                    return;
                }
                auto& Target = State.Frame->At(Ref.attachment, Base + I);
                Item->Image = Target.Image;
                Item->X = Target.Level;
                Item->Layout = Target.Original ?
                    VK_IMAGE_LAYOUT_UNDEFINED : Ref.layout;
                Item->StencilLayout = State.Pass->StencilLayouts[
                    Yukari::ColorSlots];
                Item->Aspects = Clear.aspectMask;
                Item->Clear = Clear.clearValue;
                Item->Area = Rect.rect;
                Item->Slice = Target.Slice;
            }
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdClearColorImage(
    VkCommandBuffer commandBuffer,
    VkImage image,
    VkImageLayout imageLayout,
    VkClearColorValue const* pColor,
    uint32_t rangeCount,
    VkImageSubresourceRange const* pRanges)
{
    VkClearValue Value = {};
    Value.color = *pColor;
    ::ClearImage(commandBuffer, image, imageLayout, Value, rangeCount, pRanges);
}

VKAPI_ATTR void VKAPI_CALL vkCmdClearDepthStencilImage(
    VkCommandBuffer commandBuffer,
    VkImage image,
    VkImageLayout imageLayout,
    VkClearDepthStencilValue const* pDepthStencil,
    uint32_t rangeCount,
    VkImageSubresourceRange const* pRanges)
{
    VkClearValue Value = {};
    Value.depthStencil = *pDepthStencil;
    ::ClearImage(commandBuffer, image, imageLayout, Value, rangeCount, pRanges);
}

namespace
{
    bool PrepareDraw(
        VkDevice Device,
        Yukari::GraphicsState const& State,
        Yukari::Draw* Draw,
        uint32_t Count,
        uint32_t Instances,
        uint32_t First,
        uint32_t FirstInstance,
        bool Indexed,
        int32_t BaseVertex)
    {
        auto Pipeline = State.Pipeline;
        uint64_t End = static_cast<uint64_t>(First) + Count;
        bool Robust = Device->Robust;
        if (!Pipeline || !State.Pass ||
            Pipeline->Subpass != State.Pass->Index ||
            Pipeline->ViewMask != State.Pass->ViewMask ||
            (Pipeline->DynamicPolygonMode &&
                State.PolygonMode != VK_POLYGON_MODE_FILL) ||
            // Core robustness does not permit reading outside the bound
            // index range. Its index values may address missing vertices.
            (Indexed && (!State.Indices ||
                !State.Indices->Contains(State.IndexOffset,
                    End * State.IndexBytes))))
        {
            Yukari::Trace("Unsupported draw pipeline=%u pass=%u "
                "firstInstance=%u strip=%u indexed=%u count=%u first=%u "
                "offset=%u indexBytes=%u available=%u",
                Pipeline ? 1u : 0u, State.Pass ? 1u : 0u, FirstInstance,
                Pipeline && Pipeline->Strip ? 1u : 0u, Indexed ? 1u : 0u,
                Count, First, State.IndexOffset, State.IndexBytes,
                Indexed && State.Indices ? State.Indices->Size : 0u);
            return false;
        }
        for (uint32_t N = 0; N < Yukari::VertexSlots; ++N)
        {
            auto Bytes = Pipeline->AttributeEnd[N];
            bool Instance = Pipeline->InstanceRate[N];
            auto Limit = Instance ? uint64_t(FirstInstance) + Instances : End;
            if (Bytes && (!State.Vertices[N] || (!Robust &&
                (Instance || !Indexed) &&
                !State.Vertices[N]->Contains(State.Offsets[N],
                    Bytes + (Limit - 1) * Pipeline->Stride[N]))))
            {
                Yukari::Trace("Unsupported draw vertex slot=%u bytes=%u "
                    "stride=%u count=%u first=%u", N, Bytes,
                    Pipeline->Stride[N], Count, First);
                return false;
            }
        }
        Draw->State = State;
        Draw->Phase = *State.Pass;
        Draw->State.Pass = &Draw->Phase;
        // Keep native SV_InstanceID zero-based. Shift per-instance fetches
        // once, independently of the shader's Vulkan instance base.
        for (uint32_t N = 0; N < Yukari::VertexSlots; ++N)
        {
            if (Pipeline->AttributeEnd[N] && Pipeline->InstanceRate[N])
            {
                uint64_t Start = State.Offsets[N] + uint64_t(FirstInstance) *
                    Pipeline->Stride[N];
                uint32_t Size = State.Vertices[N]->Size;
                Draw->State.Offsets[N] = Start < Size ?
                    static_cast<uint32_t>(Start) : Size;
                Yukari::Trace("Instance fetch slot=%u stride=%u start=%u", N,
                    Pipeline->Stride[N], Draw->State.Offsets[N]);
            }
        }
        Draw->First = First;
        Draw->Count = Count;
        Draw->Instances = Instances;
        Draw->FirstInstance = FirstInstance;
        Draw->Indexed = Indexed;
        Draw->BaseVertex = BaseVertex;
        if (Pipeline->StencilTest)
        {
            auto& Data = Draw->State;
            for (uint32_t I = 0; I < 2; ++I)
            {
                auto const& Face = Pipeline->Stencil[I];
                if (!Pipeline->DynamicReadMask)
                {
                    Data.CompareMask[I] = Face.compareMask;
                }
                if (!Pipeline->DynamicWriteMask)
                {
                    Data.WriteMask[I] = Face.writeMask;
                }
                if (!Pipeline->DynamicReference)
                {
                    Data.Reference[I] = Face.reference;
                }
            }
            Draw->SplitFaces = (((Data.CompareMask[0] ^ Data.CompareMask[1]) |
                (Data.WriteMask[0] ^ Data.WriteMask[1]) |
                (Data.Reference[0] ^ Data.Reference[1])) & 255u) != 0 &&
                Pipeline->Topology >= VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        }
        if (!Pipeline->DynamicBlend)
        {
            ::memcpy(Draw->State.Blend, Pipeline->BlendConstants,
                sizeof(Draw->State.Blend));
        }
        if (Pipeline->ReplicateAlpha)
        {
            for (uint32_t N = 0; N < 3; ++N)
            {
                Draw->State.Blend[N] = Draw->State.Blend[3];
            }
        }
        if (!Pipeline->DynamicViewport)
        {
            Draw->State.Viewport = Pipeline->Viewport;
        }
        if (!Pipeline->DynamicScissor)
        {
            Draw->State.Scissor = Pipeline->Scissor;
        }
        return true;
    }

    // Intersect at execution: a secondary may serve different framebuffers
    // and render areas on each replay. Never narrow its recorded scissor.
    void ClipDraw(Yukari::GraphicsState& State)
    {
        auto& Clip = State.Scissor;
        auto Limit = [](int32_t& Start, uint32_t& Size, int32_t Low,
            uint32_t Span)
        {
            auto High = std::min(int64_t(Start) + Size, int64_t(Low) + Span);
            Start = std::max(Start, Low);
            Size = High > Start ? static_cast<uint32_t>(High - Start) : 0;
        };
        Limit(Clip.offset.x, Clip.extent.width, State.Area.offset.x,
            State.Area.extent.width);
        Limit(Clip.offset.y, Clip.extent.height, State.Area.offset.y,
            State.Area.extent.height);
    }

    void RecordDraw(VkCommandBuffer Commands, uint32_t Count,
        uint32_t Instances, uint32_t First, uint32_t FirstInstance,
        bool Indexed, int32_t BaseVertex)
    {
        if (!Count || !Instances)
        {
            return;
        }
        auto Item = Commands->Append(CommandType::Draw, sizeof(Yukari::Draw));
        if (Item && !PrepareDraw(Commands->Pool->Device, Commands->Graphics,
            ::new (Item + 1) Yukari::Draw(), Count, Instances, First,
            FirstInstance, Indexed, BaseVertex))
        {
            Commands->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        }
    }

    struct IndirectDraw
    {
        Yukari::Draw Command;
        VkBuffer_T* Counter = nullptr;
        uint32_t CounterOffset = 0;
        uint32_t Maximum = 0;
        uint32_t Stride = 0;
    };

    void RecordIndirect(
        VkCommandBuffer Commands,
        VkBuffer Handle,
        VkDeviceSize Offset,
        uint32_t Count,
        bool Indexed,
        VkBuffer const* CountBuffer = nullptr,
        VkDeviceSize CountOffset = 0,
        uint32_t Stride = 0)
    {
        if (!Count && !CountBuffer)
        {
            return;
        }
        auto Device = Commands->Pool->Device;
        auto Valid = [&](VkBuffer_T* Buffer, VkDeviceSize Begin,
            VkDeviceSize Length)
        {
            return Buffer && Buffer->Device == Device && !(Begin % 4) &&
                (Buffer->Usage & VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT) &&
                Buffer->Contains(Begin, Length);
        };
        auto Buffer = Yukari::FromHandle<VkBuffer_T>(Handle);
        auto Counter = CountBuffer ?
            Yukari::FromHandle<VkBuffer_T>(*CountBuffer) : nullptr;
        auto Bytes = Indexed ? sizeof(VkDrawIndexedIndirectCommand) :
            sizeof(VkDrawIndirectCommand);
        auto Span = Count ? uint64_t(Count - 1) * Stride + Bytes : 1;
        auto const& State = Commands->Graphics;
        if (!State.Pass || !Valid(Buffer, Offset, Span) ||
            (CountBuffer ? !Device->DrawIndirectCount || Stride % 4 ||
                Stride < Bytes || !Valid(Counter, CountOffset, 4) : Count > 1))
        {
            Commands->Status = VK_ERROR_FEATURE_NOT_PRESENT;
            return;
        }
        auto Item = Commands->Append(CommandType::Draw, sizeof(IndirectDraw));
        if (Item)
        {
            Item->Indirect = Buffer;
            Item->Offset = static_cast<uint32_t>(Offset);
            auto Args = ::new (Item + 1) IndirectDraw();
            Args->Counter = Counter;
            Args->CounterOffset = static_cast<uint32_t>(CountOffset);
            Args->Maximum = Count;
            Args->Stride = Stride;
            auto& Draw = Args->Command;
            Draw.State = State;
            Draw.Phase = *State.Pass;
            Draw.State.Pass = &Draw.Phase;
            Draw.Indexed = Indexed;
        }
    }

    VkResult DrawCounter(VkDevice Device, Yukari::Draw const& Command,
        uint64_t Covered)
    {
        auto Result = Yukari::ExecuteDraw(Device->Native, Command);
        if (Result != VK_SUCCESS || !Covered)
        {
            return Result;
        }
        auto Program = Command.State.Pipeline;
        auto Offset = Program->FragmentCounter;
        auto const& Writer = *Program->FragmentWriter;
        Yukari::ComputeBindings Bindings;
        auto& Span = Bindings.Output;
        Result = Yukari::TransferFragmentOutput(Command.State, Span, false);
        if (Result != VK_SUCCESS || Offset >= Span.Bytes)
        {
            return Result;
        }
        Span.Data += Offset;
        Span.Bytes = sizeof(uint32_t);
        Bindings.Inputs[0] = Span;
        auto& Info = Bindings.Info;
        Info.Groups[0] = Info.Groups[1] = Info.Groups[2] = 1;
        Info.Writable = 1;
        Info.Bytes[0] = Span.Bytes;
        Info.Scalars = Writer.Scalars;
        Info.Scalars.Words[1] = static_cast<uint32_t>(Covered);
        Result = Yukari::Dispatch(Device->Native, Writer, Bindings, 1, 1, 1);
        if (Result == VK_SUCCESS)
        {
            Yukari::Trace("Fragment counter published offset=%u covered=%llu",
                Offset, Covered);
        }
        return Result;
    }

    // Use the original vertex shader, scissor, rasterizer and sample mask.
    // Late depth/stencil tests, blending and application queries belong to
    // the real draw, not the isolated geometric coverage pass.
    VkResult DrawCoverage(
        VkDevice Device,
        Yukari::Draw const& Command,
        VkExtent2D Extent)
    {
        auto Pipeline = *Command.State.Pipeline;
        Pipeline.PixelShader = Pipeline.CoverageShader;
        Pipeline.BlendState.Reset();
        Pipeline.DepthState.Reset();
        Pipeline.StencilTest = false;
        Pipeline.Blending = false;
        Pipeline.SeparateAlpha = false;
        Pipeline.LoadCount = 0;
        static_cast<Yukari::StageMap&>(Pipeline) = {};
        VkImage_T Image;
        Image.Device = Device;
        Image.Format = VK_FORMAT_R8G8B8A8_UNORM;
        Image.Size = Extent;
        Image.Samples = Pipeline.RasterSamples;
        Image.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_SAMPLED_BIT;
        auto Status = Yukari::CreateTexture(Image);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        VkFramebuffer_T Frame;
        Frame.Device = Device;
        Frame.Size = Extent;
        Frame.Count = 1;
        Frame.Targets[0].Image = &Image;
        Frame.Targets[0].View = Image.Target;
        Yukari::Clear(Frame.Targets[0], {}, VK_IMAGE_ASPECT_COLOR_BIT);
        VkRenderPass_T::Phase Pass;
        Pass.Color.attachment = 0;
        bool Counter = Pipeline.FragmentCounter != UINT32_MAX;
        uint64_t Covered = 0;
        auto Mark = Command;
        Mark.Samples = Counter ? &Covered : nullptr;
        Mark.Colors[0] = nullptr;
        Mark.State.Frame = &Frame;
        Mark.State.Pass = &Pass;
        Mark.State.Pipeline = &Pipeline;
        Status = Yukari::ExecuteDraw(Device->Native, Mark);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        if (Counter)
        {
            return DrawCounter(Device, Command, Covered);
        }
        VkImageView_T View;
        View.Image = &Image;
        View.Count = 1;
        Status = Yukari::CreateSampleView(View);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        auto Draw = Command;
        Draw.CoverageSource = View.Sample.Get();
        Yukari::Trace("Raster coverage t%u samples=%u mask=0x%X",
            Yukari::CoverageSlot, Image.Samples, Pipeline.SampleMask);
        return Yukari::ExecuteDraw(Device->Native, Draw);
    }

    VkResult DrawFragments(VkDevice Device, Yukari::Draw const& Command,
        VkExtent2D Extent)
    {
        if (Command.State.Pipeline->CoverageInput ||
            Command.State.Pipeline->FragmentCounter != UINT32_MAX)
        {
            return DrawCoverage(Device, Command, Extent);
        }
        auto const& Writer = Command.State.Pipeline->FragmentWriter;
        if (!Writer)
        {
            return Yukari::ExecuteDraw(Device->Native, Command);
        }
        auto Pass = Command.State.Pass;
        bool Image = Writer->Output.Image != 0;
        if (!Pass->CanRecordFragment(Image))
        {
            return VK_ERROR_DEVICE_LOST;
        }
        Yukari::ComputeBindings Bindings;
        auto& Output = Bindings.Output;
        auto Result = Yukari::TransferFragmentOutput(Command.State, Output,
            false);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        VkImage_T Records;
        Records.Device = Device;
        Records.Format = VK_FORMAT_R32G32B32A32_UINT;
        Records.Size = Extent;
        Records.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_SAMPLED_BIT;
        Result = Yukari::CreateTexture(Records);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        VkImageView_T Read;
        Read.Image = &Records;
        Read.Count = 1;
        Result = Yukari::CreateSampleView(Read);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        // All-zero records describe uncovered pixels, not stores to byte 0.
        VkFramebuffer_T::Attachment Target;
        Target.Image = &Records;
        Target.View = Records.Target;
        Yukari::Clear(Target, {}, VK_IMAGE_ASPECT_COLOR_BIT);
        auto Draw = Command;
        Draw.FragmentTarget = Target.View.Get();
        Draw.FragmentExtent = Image ? Output.Extent : nullptr;
        Result = Yukari::ExecuteDraw(Device->Native, Draw);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        Bindings.Textures[0] = Read.Sample;
        auto& Info = Bindings.Info;
        Info.Groups[0] = Extent.width;
        Info.Groups[1] = Extent.height;
        Info.Groups[2] = Image ? Yukari::TexelBytes(Writer->ImageFormats[0]) /
            sizeof(uint32_t) : 1;
        Info.Writable = Output.Bytes / 4;
        if (!Info.Writable)
        {
            Output.Data = reinterpret_cast<uint8_t*>(Bindings.Partial);
            Output.Bytes = 4;
        }
        Result = Yukari::Dispatch(Device->Native, *Writer, Bindings,
            Extent.width, Extent.height, Info.Groups[2]);
        if (Result == VK_SUCCESS && Image)
        {
            Result = Yukari::TransferFragmentOutput(Command.State, Output,
                true);
        }
        if (Result == VK_SUCCESS)
        {
            Yukari::Trace("Fragment store published size=%ux%u words=%u",
                Extent.width, Extent.height, Info.Writable);
        }
        return Result;
    }

    VkResult Rasterize(VkDevice Device, Yukari::Draw const& Command)
    {
        VkExtent2D Common = {};
        VkResult Result;
        if (Yukari::AttachmentViews::Size(Command, Common))
        {
            Yukari::AttachmentViews Matched;
            auto Draw = Command;
            Result = Matched.Transfer(Draw, Common, false);
            if (Result == VK_SUCCESS)
            {
                Result = DrawFragments(Device, Draw, Common);
            }
            if (Result == VK_SUCCESS)
            {
                Result = Matched.Transfer(Draw, Common, true);
            }
        }
        else
        {
            Result = DrawFragments(Device, Command, Common);
        }
        return Result == VK_SUCCESS && !Command.State.Pipeline->Discard ?
            Yukari::RoundTargets(Command.State) : Result;
    }

    VkResult IssueDraw(VkDevice Device, Yukari::Draw const& Command)
    {
        auto Program = Command.State.Pipeline;
        if (Program->Coverage && !Command.CoverageBit)
        {
            auto Pipeline = *Program;
            auto Draw = Command;
            Draw.State.Pipeline = &Pipeline;
            auto Count = static_cast<uint32_t>(Pipeline.RasterSamples);
            for (uint32_t Lane = 0; Lane < Count; ++Lane)
            {
                Draw.CoverageBit = 1u << Lane;
                Pipeline.SampleMask = Program->SampleMask & Draw.CoverageBit;
                if (Pipeline.SampleMask)
                {
                    auto Status = IssueDraw(Device, Draw);
                    if (Status != VK_SUCCESS)
                    {
                        return Status;
                    }
                }
            }
            return VK_SUCCESS;
        }
        auto const& Original = Command.State;
        bool Packed = false;
        if (Program->Blending && !Program->Discard)
        {
            for (uint32_t N = 0; N < Original.Pass->ColorCount; ++N)
            {
                auto Slot = Original.Pass->Ref(N).attachment;
                if (Slot != VK_ATTACHMENT_UNUSED && Yukari::Packed16(
                    Original.Target(Slot).Image->Format))
                {
                    Packed = true;
                }
            }
        }
        bool Ordered = Command.SplitFaces || Packed || Program->CoverageInput ||
            (Program->FragmentWriter && Program->FragmentCounter == UINT32_MAX);
        if (Command.Indexed && Program->PrimitiveRestart && !Program->Strip &&
            Program->Topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN)
        {
            return Yukari::RestartList(Device, Command, IssueDraw);
        }
        if (Program->Topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN ||
            (Ordered && Program->Strip))
        {
            return Yukari::AssembleList(Device, Command, IssueDraw);
        }
        if (!Ordered)
        {
            if (!Program->SplitInstances || Command.Instances == 1)
            {
                return Rasterize(Device, Command);
            }
            auto Draw = Command;
            for (uint32_t I = 0; I < Command.Instances; ++I)
            {
                Yukari::SelectInstance(Command, Draw, I);
                auto Result = Rasterize(Device, Draw);
                if (Result != VK_SUCCESS)
                {
                    return Result;
                }
            }
            return VK_SUCCESS;
        }
        // Restore packed precision before any later primitive can blend
        // with a previous fragment, including within a single draw. D3D
        // also uses just one stencil reference and mask pair per draw.
        auto Pipeline = *Program;
        if (Command.SplitFaces)
        {
            Pipeline.DynamicReadMask = Pipeline.DynamicWriteMask = true;
        }
        auto Draw = Command;
        auto& State = Draw.State;
        State.Pipeline = &Pipeline;
        Draw.Count = Pipeline.Topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST ?
            1u : Pipeline.Topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ? 2u : 3u;
        auto Primitives = Command.Count / Draw.Count;
        if (Packed)
        {
            Yukari::Trace("Packed split primitives=%u instances=%u width=%u",
                Primitives, Command.Instances, Draw.Count);
        }
        for (uint32_t I = 0; I < Command.Instances; ++I)
        {
            Yukari::SelectInstance(Command, Draw, I);
            for (uint32_t P = 0; P < Primitives; ++P)
            {
                Draw.First = Command.First + P * Draw.Count;
                if (!Command.SplitFaces)
                {
                    auto Result = Rasterize(Device, Draw);
                    if (Result != VK_SUCCESS)
                    {
                        return Result;
                    }
                    continue;
                }
                for (uint32_t Face = 0; Face < 2; ++Face)
                {
                    Pipeline.Rasterizer = Pipeline.FaceRasterizers[Face];
                    if (!Pipeline.Rasterizer)
                    {
                        continue;
                    }
                    State.Reference[0] = Original.Reference[Face];
                    State.CompareMask[0] = Original.CompareMask[Face];
                    State.WriteMask[0] = Original.WriteMask[Face];
                    auto Result = Rasterize(Device, Draw);
                    if (Result != VK_SUCCESS)
                    {
                        return Result;
                    }
                }
            }
        }
        if (Command.SplitFaces)
        {
            Yukari::Trace("Stencil split triangles=%u instances=%u",
                Primitives, Command.Instances);
        }
        return VK_SUCCESS;
    }

    // Preserve gaps and untaken stores in the private row. Publish only
    // after the ordinary draw has consumed its original vertex inputs.
    VkResult DrawVertexStores(VkDevice Device, Yukari::Draw const& Command)
    {
        auto Program = Command.State.Pipeline;
        Yukari::StorageSpan Output;
        auto Status = Yukari::GetVertexOutput(Command.State, Output, false);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        if (Output.Bytes <= Program->VertexOffset)
        {
            return IssueDraw(Device, Command);
        }
        auto Words = Program->VertexWords;
        uint32_t Bytes = std::min(Words * 4,
            Output.Bytes - Program->VertexOffset);
        VkImage_T Row;
        Row.Device = Device;
        Row.Format = VK_FORMAT_R32_UINT;
        Row.Size = { Words, 1 };
        Row.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        Status = Yukari::CreateTexture(Row);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        Yukari::ImageCopy Copy;
        Copy.Image = &Row;
        Copy.NativeRow = Output.Data + Program->VertexOffset;
        Copy.Pitch = Bytes;
        Copy.Region.extent = { Bytes / 4, 1 };
        Status = Yukari::TransferPixels(Copy);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        VkRenderPass_T::Phase Pass;
        Pass.Color.attachment = 0;
        VkFramebuffer_T Frame;
        Frame.Device = Device;
        Frame.Size = Row.Size;
        Frame.Count = 1;
        Frame.Targets[0].Image = &Row;
        Frame.Targets[0].View = Row.Target;
        auto Draw = Command;
        Draw.Samples = nullptr;
        Draw.State.Pipeline = Program->VertexWriter.get();
        Draw.State.Pass = &Pass;
        Draw.State.Frame = &Frame;
        Draw.State.Viewport = { 0, 0, static_cast<float>(Words), 1, 0, 1 };
        Draw.State.Scissor = { {}, Row.Size };
        for (uint32_t Left = Command.Instances; Left;)
        {
            auto Batch = std::min(Left, UINT32_MAX / Words);
            Left -= Batch;
            Draw.Instances = Batch * Words;
            Status = Yukari::ExecuteDraw(Device->Native, Draw);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
        }
        Status = IssueDraw(Device, Command);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        Status = Yukari::GetVertexOutput(Command.State, Output, true);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        Copy.Read = true;
        Copy.NativeRow = Output.Data + Program->VertexOffset;
        Status = Yukari::TransferPixels(Copy);
        if (Status == VK_SUCCESS)
        {
            Yukari::Trace("Vertex store offset=%u words=%u published=%u",
                Program->VertexOffset, Words, Bytes);
        }
        return Status;
    }

    bool ContinueDraws(RecordedCommand const& Item)
    {
        auto Next = Item.Next;
        if (Item.Indirect || !Next || Next->Type != CommandType::Draw ||
            Next->Indirect)
        {
            return false;
        }
        auto const& First = *reinterpret_cast<Yukari::Draw const*>(&Item + 1);
        auto const& Second = *reinterpret_cast<Yukari::Draw const*>(Next + 1);
        VkExtent2D Size = {};
        return Yukari::DrawBatch::Compatible(First, Second) &&
            !Yukari::AttachmentViews::Size(First, Size);
    }

    VkResult RunDraw(
        VkDevice Device,
        RecordedCommand const& Item,
        Invocation const* Call,
        Yukari::QueryState& Query,
        Yukari::DrawBatch* Batch)
    {
        auto Execute = [&](Yukari::Draw& Draw)
        {
            if (Call)
            {
                Draw.State.Frame = Call->Frame;
                Draw.State.Pass = &Call->Phase;
                Draw.State.Area = Call->Area;
            }
            if (!Draw.State.Frame)
            {
                return VK_ERROR_DEVICE_LOST;
            }
            ClipDraw(Draw.State);
            // Normalize the execution copy only. The VS applies the sign;
            // points, line expansion and both rasterizers need the same box.
            auto& View = Draw.State.Viewport;
            Draw.State.ReverseY = View.height < 0;
            if (View.height <= 0)
            {
                Yukari::Trace("Viewport height=%g dynamic=%u", View.height,
                    Draw.State.Pipeline->DynamicViewport ? 1u : 0u);
                View.y += View.height;
                View.height = -View.height;
            }
            auto Mask = Draw.State.Pass->ViewMask;
            uint32_t Slot = 0;
            // Keep the original vertex and instance ranges. Sparse view
            // bits select relative layers, not consecutive instance IDs.
            do
            {
                if (Mask)
                {
                    Draw.State.ViewIndex = std::countr_zero(Mask);
                    Mask &= Mask - 1;
                    Yukari::Trace("Multiview subpass=%u view=%u",
                        Draw.State.Pass->Index, Draw.State.ViewIndex);
                }
                if (Query.Active)
                {
                    if (Slot >= Query.Count)
                    {
                        return VK_ERROR_DEVICE_LOST;
                    }
                    Draw.Samples = &Query.Samples[Slot];
                    if (Query.Count > 1)
                    {
                        ++Slot;
                    }
                }
                auto Result = Draw.State.Pipeline->VertexWriter ?
                    DrawVertexStores(Device, Draw) : IssueDraw(Device, Draw);
                if (Result != VK_SUCCESS)
                {
                    return Result;
                }
            } while (Mask);
            return VK_SUCCESS;
        };
        auto Buffer = Item.Indirect;
        if (!Buffer)
        {
            auto Draw = *reinterpret_cast<Yukari::Draw const*>(&Item + 1);
            Draw.Batch = Batch;
            return Execute(Draw);
        }
        // Resolve both buffers after prior transfers and shader writes.
        // A zero count must not fetch an argument or execute any shader.
        auto const& Info = *reinterpret_cast<IndirectDraw const*>(&Item + 1);
        auto const& Saved = Info.Command;
        uint32_t Count = Info.Maximum;
        if (auto Counter = Info.Counter)
        {
            if (Counter->Memory->AccessMirror() != VK_SUCCESS)
            {
                return VK_ERROR_DEVICE_LOST;
            }
            uint32_t Value;
            ::memcpy(&Value, Counter->Memory->Host + Counter->Offset +
                Info.CounterOffset, sizeof(Value));
            Count = std::min(Value, Info.Maximum);
            Yukari::Trace("Draw count offset=%u value=%u max=%u stride=%u "
                "draws=%u indexed=%u", Info.CounterOffset, Value, Info.Maximum,
                Info.Stride, Count, Saved.Indexed ? 1u : 0u);
        }
        if (Count && Buffer->Memory->AccessMirror() != VK_SUCCESS)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        for (uint32_t N = 0; N < Count; ++N)
        {
            // The full strided range was checked in 64 bits at recording.
            uint32_t Offset = Item.Offset + N * Info.Stride;
            auto Data = Buffer->Memory->Host + Buffer->Offset + Offset;
            VkDrawIndexedIndirectCommand Args = {};
            if (Saved.Indexed)
            {
                ::memcpy(&Args, Data, sizeof(Args));
            }
            else
            {
                VkDrawIndirectCommand Plain;
                ::memcpy(&Plain, Data, sizeof(Plain));
                Args.indexCount = Plain.vertexCount;
                Args.instanceCount = Plain.instanceCount;
                Args.firstIndex = Plain.firstVertex;
                Args.firstInstance = Plain.firstInstance;
            }
            Yukari::Trace("Indirect draw indexed=%u offset=%u count=%u "
                "instances=%u first=%u base=%d", Saved.Indexed ? 1u : 0u,
                Offset, Args.indexCount, Args.instanceCount,
                Args.firstIndex, Args.vertexOffset);
            if (!Args.indexCount || !Args.instanceCount)
            {
                continue;
            }
            Yukari::Draw Draw;
            if (!PrepareDraw(Device, Saved.State, &Draw, Args.indexCount,
                Args.instanceCount, Args.firstIndex, Args.firstInstance,
                Saved.Indexed, Args.vertexOffset))
            {
                return VK_ERROR_DEVICE_LOST;
            }
            auto Status = Execute(Draw);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
        }
        return VK_SUCCESS;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndirectCountKHR(
    VkCommandBuffer commandBuffer,
    VkBuffer buffer,
    VkDeviceSize offset,
    VkBuffer countBuffer,
    VkDeviceSize countBufferOffset,
    uint32_t maxDrawCount,
    uint32_t stride)
{
    ::RecordIndirect(commandBuffer, buffer, offset, maxDrawCount, false,
        &countBuffer, countBufferOffset, stride);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndexedIndirectCountKHR(
    VkCommandBuffer commandBuffer,
    VkBuffer buffer,
    VkDeviceSize offset,
    VkBuffer countBuffer,
    VkDeviceSize countBufferOffset,
    uint32_t maxDrawCount,
    uint32_t stride)
{
    ::RecordIndirect(commandBuffer, buffer, offset, maxDrawCount, true,
        &countBuffer, countBufferOffset, stride);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndirect(
    VkCommandBuffer commandBuffer,
    VkBuffer buffer,
    VkDeviceSize offset,
    uint32_t drawCount,
    uint32_t stride)
{
    UNREFERENCED_PARAMETER(stride);
    ::RecordIndirect(commandBuffer, buffer, offset, drawCount, false);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndexedIndirect(
    VkCommandBuffer commandBuffer,
    VkBuffer buffer,
    VkDeviceSize offset,
    uint32_t drawCount,
    uint32_t stride)
{
    UNREFERENCED_PARAMETER(stride);
    ::RecordIndirect(commandBuffer, buffer, offset, drawCount, true);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDraw(
    VkCommandBuffer commandBuffer,
    uint32_t vertexCount,
    uint32_t instanceCount,
    uint32_t firstVertex,
    uint32_t firstInstance)
{
    ::RecordDraw(commandBuffer, vertexCount, instanceCount, firstVertex,
        firstInstance, false, 0);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndexed(
    VkCommandBuffer commandBuffer,
    uint32_t indexCount,
    uint32_t instanceCount,
    uint32_t firstIndex,
    int32_t vertexOffset,
    uint32_t firstInstance)
{
    ::RecordDraw(commandBuffer, indexCount, instanceCount, firstIndex,
        firstInstance, true, vertexOffset);
}

namespace
{
    bool InBounds(
        VkImage_T const& Image,
        VkImageSubresourceLayers const& Layers,
        VkOffset3D Offset,
        VkExtent3D Size)
    {
        if (Layers.mipLevel >= Image.Levels || !Layers.layerCount ||
            Layers.baseArrayLayer >= Image.Layers ||
            Layers.layerCount > Image.Layers - Layers.baseArrayLayer ||
            Offset.x < 0 || Offset.y < 0 ||
            Offset.z < 0 || !Size.depth ||
            Size.depth > Image.Planes(Layers.mipLevel) ||
            static_cast<uint32_t>(Offset.z) >
                Image.Planes(Layers.mipLevel) - Size.depth ||
            !Size.width || !Size.height)
        {
            return false;
        }
        auto Limit = Image.Extent(Layers.mipLevel);
        if (Yukari::Etc(Image.Format) &&
            ((Offset.x | Offset.y) % 4 ||
                (Size.width % 4 && Offset.x + Size.width != Limit.width) ||
                (Size.height % 4 && Offset.y + Size.height != Limit.height)))
        {
            return false;
        }
        return Size.width <= Limit.width && Size.height <= Limit.height &&
            static_cast<uint32_t>(Offset.x) <= Limit.width - Size.width &&
            static_cast<uint32_t>(Offset.y) <= Limit.height - Size.height;
    }

    bool BlitBounds(
        VkImage_T const& Image,
        VkImageSubresourceLayers const& Layers,
        VkOffset3D const* Corners)
    {
        VkImageAspectFlags Aspects = Image.Depth() ? VK_IMAGE_ASPECT_DEPTH_BIT :
            VK_IMAGE_ASPECT_COLOR_BIT;
        if (Image.Stencil())
        {
            Aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
        }
        if (Image.Linear || !Image.Texture ||
            Image.Samples != VK_SAMPLE_COUNT_1_BIT || !Layers.aspectMask ||
            (Layers.aspectMask & ~Aspects) ||
            Layers.mipLevel >= Image.Levels || !Layers.layerCount ||
            Layers.baseArrayLayer >= Image.Layers ||
            Layers.layerCount > Image.Layers - Layers.baseArrayLayer)
        {
            return false;
        }
        auto Size = Image.Extent(Layers.mipLevel);
        for (uint32_t N = 0; N < 2; ++N)
        {
            auto const& Point = Corners[N];
            if (Point.x < 0 || Point.y < 0 ||
                static_cast<uint32_t>(Point.x) > Size.width ||
                static_cast<uint32_t>(Point.y) > Size.height ||
                Point.z < 0 || static_cast<uint32_t>(Point.z) >
                    Image.Planes(Layers.mipLevel))
            {
                return false;
            }
        }
        return true;
    }

    void CopyImageRegions(
        VkCommandBuffer Commands,
        VkBuffer BufferHandle,
        VkImage ImageHandle,
        VkImageLayout Layout,
        uint32_t Count,
        VkBufferImageCopy const* Regions,
        bool Read)
    {
        auto Image = VkImage_T::Bound(ImageHandle);
        auto Buffer = Yukari::FromHandle<VkBuffer_T>(BufferHandle);
        for (uint32_t Index = 0; Index < Count; ++Index)
        {
            auto const& Region = Regions[Index];
            auto const& Size = Region.imageExtent;
            auto const& Offset = Region.imageOffset;
            uint64_t Pitch = Image->Units(Region.bufferRowLength ?
                Region.bufferRowLength : Size.width);
            auto W = Image->Units(Size.width);
            auto H = Image->Units(Size.height);
            auto const& Layers = Region.imageSubresource;
            bool Stencil = Layers.aspectMask == VK_IMAGE_ASPECT_STENCIL_BIT;
            auto Unit = Stencil ? 1u : Image->Stencil() ? 4u : Image->Bytes();
            Pitch *= Unit;
            auto Rows = Image->Units(Region.bufferImageHeight ?
                Region.bufferImageHeight : Size.height);
            uint64_t Slice = Pitch * Rows;
            uint32_t Planes = Image->Volume ? Size.depth : Layers.layerCount;
            auto Usage = Read ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT :
                VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            if (!(Image->UsageFor(Layers.aspectMask) & Usage) ||
                !Image->Texture || Pitch > UINT32_MAX || Rows < H ||
                Pitch < uint64_t(W) * Unit ||
                (Stencil && !Image->Stencil()) ||
                !::InBounds(*Image, Layers, Offset, Size) ||
                (Planes > 1 && Slice > Buffer->Size) ||
                !Buffer->Contains(Region.bufferOffset,
                    (Planes - 1) * Slice +
                    (H - 1) * Pitch + W * Unit))
            {
                Commands->Status = VK_ERROR_FEATURE_NOT_PRESENT;
                return;
            }
            for (uint32_t N = 0; N < Planes; ++N)
            {
                auto Item = Commands->Append(CommandType::ImageCopy,
                    sizeof(Yukari::ImageCopy));
                if (!Item)
                {
                    return;
                }
                Item->Layout = Layout;
                auto Copy = ::new (Item + 1) Yukari::ImageCopy();
                Copy->Image = Image->Volume ? Image :
                    Image->Layer(Layers.baseArrayLayer + N);
                Copy->Slice = Image->Volume ? Offset.z + N : 0;
                Copy->Memory = Buffer->Memory;
                Copy->Level = Layers.mipLevel;
                Copy->Read = Read;
                Copy->Stencil = Stencil;
                Copy->Offset = Buffer->Offset + static_cast<uint32_t>(
                    Region.bufferOffset + Slice * N);
                Copy->Pitch = static_cast<uint32_t>(Pitch);
                auto Block = Yukari::Etc(Image->Format) ? 4 : 1;
                Copy->Region = { { Offset.x / Block, Offset.y / Block },
                    { W, H } };
            }
        }
    }
}

template<typename RegionType>
static void CopyImages(
    VkCommandBuffer commandBuffer,
    VkImage srcImage,
    VkImageLayout srcImageLayout,
    VkImage dstImage,
    VkImageLayout dstImageLayout,
    uint32_t regionCount,
    RegionType const* pRegions,
    bool Resolve)
{
    auto Source = VkImage_T::Bound(srcImage);
    auto Target = VkImage_T::Bound(dstImage);
    for (uint32_t Index = 0; Index < regionCount; ++Index)
    {
        auto const& Region = pRegions[Index];
        auto const& From = Region.srcSubresource;
        auto const& To = Region.dstSubresource;
        bool Multisample = Source->Samples != VK_SAMPLE_COUNT_1_BIT;
        bool Invalid = Resolve ? (!Multisample || Source->Depth() ||
            Target->Samples != VK_SAMPLE_COUNT_1_BIT) :
            Source->Samples != Target->Samples;
        // Color copies use typed per-sample loads, not a whole-resource
        // CopyResource. Depth/stencil requires independent aspect handling.
        if (Multisample && !Resolve && Source->Depth())
        {
            Invalid = true;
        }
        bool Blocks = Yukari::Etc(Source->Format);
        bool Destination = Yukari::Etc(Target->Format);
        bool Compatible = Source->Format == Target->Format ||
            (!Multisample && !Source->Depth() && !Target->Depth() &&
                Source->Bytes() == Target->Bytes());
        auto Extent = Region.extent;
        if (Blocks != Destination)
        {
            // Extent is in source texels, but one compressed block maps
            // to one equal-sized uncompressed texel in either direction.
            Extent.width = Source->Units(Extent.width);
            Extent.height = Source->Units(Extent.height);
            if (Destination && To.mipLevel < Target->Levels)
            {
                auto Size = Target->Extent(To.mipLevel);
                auto Fit = [](uint32_t Units, uint32_t Limit, int32_t Offset)
                {
                    auto Start = static_cast<uint32_t>(Offset);
                    if (Start >= Limit || Units > (Limit - Start + 3) / 4)
                    {
                        return 0u;
                    }
                    return std::min(Units * 4, Limit - Start);
                };
                Extent.width = Fit(Extent.width, Size.width,
                    Region.dstOffset.x);
                Extent.height = Fit(Extent.height, Size.height,
                    Region.dstOffset.y);
            }
        }
        // In a 2D array to volume copy the same count denotes array
        // layers on one side and mip-relative Z slices on the other.
        auto SourceExtent = Region.extent;
        auto Planes = From.layerCount;
        bool Slices = Source->Volume != Target->Volume;
        if (Slices)
        {
            Planes = Region.extent.depth;
            Invalid |= Resolve || Source->SingleRow || Target->SingleRow ||
                From.layerCount != (Source->Volume ? 1u : Planes) ||
                To.layerCount != (Target->Volume ? 1u : Planes) ||
                From.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT ||
                To.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT;
            if (Source->Volume)
            {
                Extent.depth = 1;
            }
            else
            {
                SourceExtent.depth = 1;
            }
        }
        else
        {
            Invalid |= From.layerCount != To.layerCount;
        }
        auto Read = Source->UsageFor(From.aspectMask);
        auto Write = Target->UsageFor(To.aspectMask);
        if (Invalid || !Source->Texture || !Target->Texture ||
            !(Read & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
            !(Write & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
            (Source->Linear && !Source->Memory) ||
            (Source->Volume && Source == Target) ||
            (Target->Linear && !Target->Memory) || !Compatible ||
            !::InBounds(*Source, From, Region.srcOffset, SourceExtent) ||
            !::InBounds(*Target, To, Region.dstOffset, Extent))
        {
            commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
            return;
        }
        for (uint32_t Layer = 0; Layer < Planes; ++Layer)
        {
            auto Item = commandBuffer->Append(Resolve ? CommandType::Resolve :
                CommandType::TextureCopy, sizeof(Yukari::TextureCopy));
            if (!Item)
            {
                return;
            }
            Item->Old = srcImageLayout;
            Item->Layout = dstImageLayout;
            auto Copy = ::new (Item + 1) Yukari::TextureCopy();
            Copy->Source = Source->Volume ? Source :
                Source->Layer(From.baseArrayLayer + Layer);
            Copy->Target = Target->Volume ? Target :
                Target->Layer(To.baseArrayLayer + Layer);
            Copy->Region.srcSubresource = From;
            Copy->Region.dstSubresource = To;
            Copy->Region.srcOffset = Region.srcOffset;
            Copy->Region.dstOffset = Region.dstOffset;
            Copy->Region.extent = Region.extent;
            if (Slices)
            {
                auto& Offset = Source->Volume ? Copy->Region.srcOffset :
                    Copy->Region.dstOffset;
                Offset.z += static_cast<int32_t>(Layer);
                Copy->Region.extent.depth = 1;
            }
            Copy->Region.srcSubresource.baseArrayLayer = 0;
            Copy->Region.dstSubresource.baseArrayLayer = 0;
            Copy->Region.srcSubresource.layerCount = 1;
            Copy->Region.dstSubresource.layerCount = 1;
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyImage(
    VkCommandBuffer commandBuffer,
    VkImage srcImage,
    VkImageLayout srcImageLayout,
    VkImage dstImage,
    VkImageLayout dstImageLayout,
    uint32_t regionCount,
    VkImageCopy const* pRegions)
{
    ::CopyImages(commandBuffer, srcImage, srcImageLayout, dstImage,
        dstImageLayout, regionCount, pRegions, false);
}

VKAPI_ATTR void VKAPI_CALL vkCmdResolveImage(
    VkCommandBuffer commandBuffer,
    VkImage srcImage,
    VkImageLayout srcImageLayout,
    VkImage dstImage,
    VkImageLayout dstImageLayout,
    uint32_t regionCount,
    VkImageResolve const* pRegions)
{
    ::CopyImages(commandBuffer, srcImage, srcImageLayout, dstImage,
        dstImageLayout, regionCount, pRegions, true);
}

VKAPI_ATTR void VKAPI_CALL vkCmdBlitImage(
    VkCommandBuffer commandBuffer,
    VkImage srcImage,
    VkImageLayout srcImageLayout,
    VkImage dstImage,
    VkImageLayout dstImageLayout,
    uint32_t regionCount,
    VkImageBlit const* pRegions,
    VkFilter filter)
{
    auto Source = VkImage_T::Bound(srcImage);
    auto Target = VkImage_T::Bound(dstImage);
    bool Depth = Source->Depth() || Target->Depth();
    bool Integer = Yukari::IntegerStorage(Source->Format);
    if ((Depth && Source->Format != Target->Format) ||
        Integer != Yukari::IntegerStorage(Target->Format) ||
        Yukari::SignedStorage(Source->Format) !=
            Yukari::SignedStorage(Target->Format) ||
        (filter != VK_FILTER_NEAREST &&
            (Depth || Integer || filter != VK_FILTER_LINEAR)))
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    for (uint32_t N = 0; N < regionCount; ++N)
    {
        auto const& Region = pRegions[N];
        auto const& From = Region.srcSubresource;
        auto const& To = Region.dstSubresource;
        auto End = Region.dstOffsets;
        auto Read = Source->UsageFor(From.aspectMask);
        auto Write = Target->UsageFor(To.aspectMask);
        if (!(Read & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
            !(Write & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
            !::BlitBounds(*Source, From, Region.srcOffsets) ||
            !::BlitBounds(*Target, To, End) ||
            From.aspectMask != To.aspectMask ||
            From.layerCount != To.layerCount ||
            End[0].x == End[1].x || End[0].y == End[1].y ||
            End[0].z == End[1].z)
        {
            commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
            return;
        }
        for (uint32_t Layer = 0; Layer < From.layerCount; ++Layer)
        {
            auto Item = commandBuffer->Append(CommandType::Blit,
                sizeof(Yukari::Blit));
            if (!Item)
            {
                return;
            }
            Item->Old = srcImageLayout;
            Item->Layout = dstImageLayout;
            ::new (Item + 1) Yukari::Blit{
                Source->Layer(From.baseArrayLayer + Layer),
                Target->Layer(To.baseArrayLayer + Layer), Region, filter };
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyBufferToImage(
    VkCommandBuffer commandBuffer,
    VkBuffer srcBuffer,
    VkImage dstImage,
    VkImageLayout dstImageLayout,
    uint32_t regionCount,
    VkBufferImageCopy const* pRegions)
{
    ::CopyImageRegions(commandBuffer, srcBuffer, dstImage, dstImageLayout,
        regionCount, pRegions, false);
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyImageToBuffer(
    VkCommandBuffer commandBuffer,
    VkImage srcImage,
    VkImageLayout srcImageLayout,
    VkBuffer dstBuffer,
    uint32_t regionCount,
    VkBufferImageCopy const* pRegions)
{
    ::CopyImageRegions(commandBuffer, dstBuffer, srcImage, srcImageLayout,
        regionCount, pRegions, true);
}

VKAPI_ATTR void VKAPI_CALL vkCmdPipelineBarrier(
    VkCommandBuffer commandBuffer,
    VkPipelineStageFlags srcStageMask,
    VkPipelineStageFlags dstStageMask,
    VkDependencyFlags dependencyFlags,
    uint32_t memoryBarrierCount,
    VkMemoryBarrier const* pMemoryBarriers,
    uint32_t bufferMemoryBarrierCount,
    VkBufferMemoryBarrier const* pBufferMemoryBarriers,
    uint32_t imageMemoryBarrierCount,
    VkImageMemoryBarrier const* pImageMemoryBarriers)
{
    UNREFERENCED_PARAMETER(memoryBarrierCount);
    UNREFERENCED_PARAMETER(pMemoryBarriers);
    if (commandBuffer->Status != VK_SUCCESS)
    {
        return;
    }
    VkDependencyFlags Supported = VK_DEPENDENCY_BY_REGION_BIT;
    auto Pass = commandBuffer->Graphics.Pass;
    if (Pass && Pass->ViewMask)
    {
        // All views of one draw finish before the next draw starts.
        Supported |= VK_DEPENDENCY_VIEW_LOCAL_BIT;
    }
    if (dependencyFlags & ~Supported)
    {
        commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
        return;
    }
    for (uint32_t Index = 0; Index < bufferMemoryBarrierCount; ++Index)
    {
        VkBufferMemoryBarrier const& Barrier = pBufferMemoryBarriers[Index];
        auto Buffer = Yukari::FromHandle<VkBuffer_T>(Barrier.buffer);
        if (Barrier.srcQueueFamilyIndex != Barrier.dstQueueFamilyIndex ||
            !Buffer || Buffer->Device != commandBuffer->Pool->Device ||
            !Buffer->Contains(Barrier.offset,
                Barrier.size == VK_WHOLE_SIZE ? 1 : Barrier.size))
        {
            commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
            return;
        }
    }
    if (auto Item = commandBuffer->Append(CommandType::Barrier))
    {
        constexpr VkPipelineStageFlags Ordered =
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT |
            VK_PIPELINE_STAGE_TRANSFER_BIT |
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        if (!imageMemoryBarrierCount &&
            !(srcStageMask & ~Ordered) &&
            !(dstStageMask & ~Ordered))
        {
            Item->Dependency = dstStageMask;
        }
    }
    for (uint32_t Index = 0; Index < imageMemoryBarrierCount; ++Index)
    {
        auto const& Barrier = pImageMemoryBarriers[Index];
        auto Image = VkImage_T::Bound(Barrier.image);
        if (Barrier.srcQueueFamilyIndex != Barrier.dstQueueFamilyIndex ||
            Image->Device != commandBuffer->Pool->Device || !Image->Texture)
        {
            commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
            return;
        }
        auto const& Range = Barrier.subresourceRange;
        uint32_t First = Range.baseMipLevel;
        uint32_t Count = Range.levelCount == VK_REMAINING_MIP_LEVELS ?
            Image->Levels - First : Range.levelCount;
        uint32_t Base = Range.baseArrayLayer;
        uint32_t Layers = Range.layerCount == VK_REMAINING_ARRAY_LAYERS ?
            Image->Layers - Base : Range.layerCount;
        if (First >= Image->Levels || Count > Image->Levels - First ||
            Base >= Image->Layers || Layers > Image->Layers - Base)
        {
            commandBuffer->Status = VK_ERROR_FEATURE_NOT_PRESENT;
            return;
        }
        auto Write = Image->Depth() ?
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT :
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        constexpr VkAccessFlags Reads = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT |
            VK_ACCESS_SHADER_READ_BIT;
        if (Layers > 1 && Barrier.oldLayout == Barrier.newLayout &&
            Barrier.newLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
            (Barrier.srcAccessMask & Write) &&
            (Barrier.dstAccessMask & Reads) &&
            (Image->Usage & (VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT |
                VK_IMAGE_USAGE_SAMPLED_BIT)))
        {
            for (uint32_t N = 0; N < Count; ++N)
            {
                auto Item = commandBuffer->Append(CommandType::Transition);
                if (!Item)
                {
                    return;
                }
                Item->Image = Image->Layer(Base);
                Item->X = First + N;
                Item->Y = Layers;
                Item->Aspects = Range.aspectMask;
                Item->Old = Barrier.oldLayout;
                Item->Layout = Barrier.newLayout;
            }
            continue;
        }
        for (uint32_t Layer = 0; Layer < Layers; ++Layer)
        {
            for (uint32_t N = 0; N < Count; ++N)
            {
                commandBuffer->Transition(
                    Image->Layer(Base + Layer),
                    Barrier.oldLayout,
                    Barrier.newLayout,
                    First + N,
                    Range.aspectMask);
            }
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdWaitEvents(
    VkCommandBuffer commandBuffer,
    uint32_t eventCount,
    VkEvent const* pEvents,
    VkPipelineStageFlags srcStageMask,
    VkPipelineStageFlags dstStageMask,
    uint32_t memoryBarrierCount,
    VkMemoryBarrier const* pMemoryBarriers,
    uint32_t bufferMemoryBarrierCount,
    VkBufferMemoryBarrier const* pBufferMemoryBarriers,
    uint32_t imageMemoryBarrierCount,
    VkImageMemoryBarrier const* pImageMemoryBarriers)
{
    for (uint32_t I = 0; I < eventCount; ++I)
    {
        auto Item = commandBuffer->Append(CommandType::WaitEvent);
        if (!Item)
        {
            return;
        }
        Item->Event = pEvents[I];
    }
    ::vkCmdPipelineBarrier(commandBuffer, srcStageMask, dstStageMask, 0,
        memoryBarrierCount, pMemoryBarriers, bufferMemoryBarrierCount,
        pBufferMemoryBarriers, imageMemoryBarrierCount, pImageMemoryBarriers);
}

// Read indirect arguments only during submission, after every prior writer.
// This also observes coherent host changes between command buffer replays.
static VkResult ReadDispatch(
    RecordedCommand const& Item,
    VkDispatchIndirectCommand& Groups)
{
    auto Buffer = Item.Indirect;
    if (!Buffer->Contains(Item.Offset, sizeof(Groups)) ||
        Buffer->Memory->AccessMirror() != VK_SUCCESS)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    auto Data = Buffer->Memory->Host + Buffer->Offset + Item.Offset;
    ::memcpy(&Groups, Data, sizeof(Groups));
    Yukari::Trace("Dispatch indirect offset=%u groups=%u,%u,%u", Item.Offset,
        Groups.x, Groups.y, Groups.z);
    return Groups.x <= Yukari::MaxGroupCountX &&
        Groups.y <= Yukari::MaxGroupCountY &&
        Groups.z <= Yukari::MaxGroupCountZ ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
}

static VkResult RunDispatch(
    Yukari::NativeDevice const& Native,
    VkPipeline_T const& Pipeline,
    Yukari::ComputeBindings& Bindings)
{
    auto FirstOutput = Bindings.Output;
    auto View = [&](uint32_t Pass)
    {
        return Pass ? Bindings.Additional[Pass - 1] : FirstOutput;
    };
    auto Groups = Bindings.Info.Groups;
    uint32_t X = Groups[0];
    uint32_t Y = Groups[1];
    uint32_t Z = Groups[2];
    uint64_t Remaining = static_cast<uint64_t>(X) * Y * Z;
    // Defer every output, including the last. A conflict on any pass
    // must leave all original input words available for ordered replay.
    auto PrepareFlags = [&]() -> uint32_t
    {
        if (Z != 1 ||
            Bindings.Base.X ||
            Bindings.Base.Y ||
            Bindings.Base.Z ||
            Bindings.Passes != Pipeline.AliasCount + 1)
        {
            return 0;
        }
        uint64_t Words = Remaining;
        if (Pipeline.Paired)
        {
            Words *= Pipeline.LocalSizeX * Pipeline.LocalSizeY;
        }
        if (Words > Yukari::MaxStorageBytes / sizeof(uint32_t))
        {
            return 0;
        }
        auto Bytes = static_cast<uint32_t>(Words * sizeof(uint32_t));
        for (uint32_t Pass = 0; Pass < Bindings.Passes; ++Pass)
        {
            auto Span = View(Pass);
            // The flag suffix can span additional private windows.
            if (Span.Discard ||
                Span.Bytes < Bytes ||
                Span.Bytes % sizeof(uint32_t) ||
                Span.Bytes > UINT32_MAX - Bytes)
            {
                return 0;
            }
            // Preserve the ordered snapshot if the larger allocation fails.
            auto Data = new (std::nothrow) uint8_t[Span.Bytes + Bytes];
            if (!Data)
            {
                return 0;
            }
            Bindings.Snapshot[Pass].reset(Data);
            ::memset(Data + Span.Bytes, 0, Bytes);
        }
        return Bytes;
    };
    uint32_t FlagBytes = 0;
    bool Partition = false;
    if (Pipeline.Paired)
    {
        FlagBytes = PrepareFlags();
        if (!FlagBytes)
        {
            return VK_NOT_READY;
        }
    }
    else if (Pipeline.PartitionJournal &&
        Bindings.CheckJournal &&
        Remaining > 1)
    {
        FlagBytes = PrepareFlags();
        Partition = FlagBytes != 0;
    }
    Yukari::Trace("Compute work groups=%u,%u,%u passes=%u batch=%u",
        X, Y, Z, Bindings.Passes, Partition ? 0u : Pipeline.OrderedBatch);
    std::unique_ptr<uint8_t[]> Progress[Yukari::StorageSlots];
    for (uint64_t First = 0; Remaining;)
    {
        uint64_t Count = Remaining;
        if (Partition)
        {
            // One complete journal per physical group, zero cursor.
            Bindings.Info.Scalars.Words[3] = 1;
            Bindings.Info.Scalars.Words[4] = 1;
        }
        else if (Pipeline.OrderedBatch)
        {
            if (Count > Pipeline.OrderedBatch)
            {
                Count = Pipeline.OrderedBatch;
            }
            // b0 c7 is otherwise used for independent scalar constants.
            auto Cursor = Bindings.Info.Scalars.Words;
            Cursor[0] = static_cast<uint32_t>(First % Groups[0]);
            Cursor[1] = static_cast<uint32_t>(First / Groups[0] % Groups[1]);
            Cursor[2] = static_cast<uint32_t>(First / Groups[0] / Groups[1]);
            Cursor[3] = static_cast<uint32_t>(Count);
            X = Y = Z = 1;
            Yukari::Trace("Ordered batch origin=%u,%u,%u groups=%u",
                Cursor[0], Cursor[1], Cursor[2], Cursor[3]);
        }
        bool Conflict = false;
        for (uint32_t Pass = 0; Pass < Bindings.Passes; ++Pass)
        {
            Bindings.Output = View(Pass);
            if (auto Data = Bindings.Snapshot[Pass].get())
            {
                auto Prior = Progress[Pass].get();
                ::memcpy(
                    Data,
                    Prior ? Prior : Bindings.Output.Data,
                    Bindings.Output.Bytes);
                Bindings.Output.Data = Data;
            }
            Bindings.Info.OutputMask = Bindings.Masks[Pass];
            auto& Output = Bindings.Output;
            if (Bindings.Passes > 1)
            {
                Yukari::Trace("Compute replay pass=%u mask=%u bytes=%u",
                    Pass, Bindings.Info.OutputMask, Output.Bytes);
            }
            ::memcpy(Bindings.Info.Extent, Output.Extent,
                sizeof(Bindings.Info.Extent));
            Bindings.Info.Writable = Output.Discard ? 0 :
                Output.Bytes / (4 / Pipeline.Lanes);
            if (Output.Discard)
            {
                Yukari::Trace("Storage discard pass=%u writable=0", Pass);
            }
            // The private overflow word follows the writable elements,
            // even for an odd number of halfwords or an empty target.
            auto FlagOffset = Bindings.Info.Writable * (4 / Pipeline.Lanes);
            if (Bindings.CheckJournal && !Partition)
            {
                ::memset(Output.Data + FlagOffset, 0, sizeof(uint32_t));
                Output.Bytes += sizeof(uint32_t);
            }
            Output.Bytes += FlagBytes;
            auto Result = Yukari::Dispatch(Native, Pipeline, Bindings, X, Y, Z);
            Output.Bytes -= FlagBytes;
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
            if (!Pass && Pipeline.ProducerMask)
            {
                // The trailing loop reads the completed producer. Keep its
                // bytes private until all consumers have finished as well.
                for (uint32_t I = 0; I < Pipeline.InputCount; ++I)
                {
                    auto& Input = Bindings.Inputs[I];
                    if (Input.Data == FirstOutput.Data &&
                        Input.Bytes == FirstOutput.Bytes)
                    {
                        Input.Data = Output.Data;
                    }
                }
            }
            if (FlagBytes &&
                ::memchr(Output.Data + Output.Bytes, 1, FlagBytes))
            {
                if (Pipeline.Paired)
                {
                    return VK_NOT_READY;
                }
                Conflict = true;
                break;
            }
            if (Bindings.CheckJournal && !Partition)
            {
                uint32_t Overflow;
                ::memcpy(&Overflow, Output.Data + FlagOffset, sizeof(Overflow));
                if (Overflow)
                {
                    Yukari::Trace("Storage journal capacity exceeded");
                    return VK_ERROR_DEVICE_LOST;
                }
            }
        }
        if (Conflict)
        {
            Yukari::Trace("Journal partition rejected: ordered GPU replay");
            Bindings.Info.Scalars.Words[4] = 0;
            Partition = false;
            FlagBytes = 0;
            continue;
        }
        if (Partition)
        {
            Yukari::Trace("Journal partition verified groups=%llu", Count);
        }
        for (uint32_t Pass = 0; Pass < Bindings.Passes; ++Pass)
        {
            if (auto Data = Bindings.Snapshot[Pass].get())
            {
                auto Output = View(Pass);
                if (Count < Remaining)
                {
                    // A later group may still overflow during ordered replay.
                    // Forward completed batches through private views until
                    // every group has succeeded on every output.
                    auto& Prior = Progress[Pass];
                    if (!Prior)
                    {
                        Prior.reset(new (std::nothrow) uint8_t[Output.Bytes]);
                        if (!Prior)
                        {
                            return VK_ERROR_OUT_OF_HOST_MEMORY;
                        }
                        for (uint32_t I = 0; I < Pipeline.InputCount; ++I)
                        {
                            auto& Input = Bindings.Inputs[I];
                            if (Input.Data == Output.Data &&
                                Input.Bytes == Output.Bytes)
                            {
                                Input.Data = Prior.get();
                            }
                        }
                    }
                    Output.Data = Prior.get();
                }
                ::memcpy(Output.Data, Data, Output.Bytes);
            }
        }
        First += Count;
        Remaining -= Count;
    }
    if (Bindings.Passes > 1)
    {
        Yukari::Trace("Compute storage passes=%u", Bindings.Passes);
    }
    return VK_SUCCESS;
}

static VkResult ClearInherited(RecordedCommand const& Item,
    Invocation const* Call)
{
    if (!Call || !Call->Frame || !::Contains(Call->Area, Item.Area) ||
        Item.Y >= Call->Frame->Layers || Item.Z > Call->Frame->Layers - Item.Y)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    auto Ref = Call->Phase.Ref(Item.X);
    auto Mask = Call->Phase.ViewMask;
    auto Layers = Mask ? Call->Frame->Layers : Item.Z;
    for (uint32_t I = 0; I < Layers; ++I)
    {
        if (Mask && !(Mask & (1u << I)))
        {
            continue;
        }
        auto& Target = Call->Frame->At(Ref.attachment, Item.Y + I);
        if (!Target.Original && !Target.Image->Matches(
            Target.Level,
            Ref.layout,
            Item.Aspects,
            Call->Phase.StencilLayouts[Item.X]))
        {
            return VK_ERROR_DEVICE_LOST;
        }
        auto Result = Yukari::ClearRegion(*Target.Image, Target.Level,
            Target.Slice, Item.Area, Item.Aspects, Item.Clear);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    return VK_SUCCESS;
}

// A host event or timeline signal may follow vkQueueSubmit. Own the
// submitted handles and values while the native context is relinquished.
struct Yukari::QueueWork
{
    struct SemaphoreOp
    {
        VkSemaphore Handle = VK_NULL_HANDLE;
        uint64_t Value = 1; // A binary wait consumes the signaled state.
    };

    QueueWork* Next = nullptr;
    std::unique_ptr<SemaphoreOp[]> Semaphores;
    std::unique_ptr<VkCommandBuffer[]> Buffers;
    uint32_t Waits = 0;
    uint32_t Signals = 0;
    uint32_t BinaryWaits = 0;
    uint32_t BinarySignals = 0;
    uint32_t Count = 0;
    uint32_t Index = 0;
    uint32_t Dispatches = 0;
    VkFence Fence = VK_NULL_HANDLE;
    bool Started = false;
    RecordedCommand* Stopped = nullptr;
    RecordedCommand* Caller = nullptr;
    QueryState Query;

    VkResult Initialize(VkSubmitInfo const& Info)
    {
        this->Waits = Info.waitSemaphoreCount;
        this->Signals = Info.signalSemaphoreCount;
        this->Count = Info.commandBufferCount;
        if (this->Waits > UINT32_MAX - this->Signals ||
            this->Waits + this->Signals > SIZE_MAX / sizeof(SemaphoreOp) ||
            this->Count > SIZE_MAX / sizeof(VkCommandBuffer))
        {
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        uint32_t Total = this->Waits + this->Signals;
        if (Total)
        {
            VkTimelineSemaphoreSubmitInfo const* Timeline = nullptr;
            auto Node = static_cast<VkBaseInStructure const*>(Info.pNext);
            for (; Node; Node = Node->pNext)
            {
                if (Node->sType ==
                    VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO)
                {
                    Timeline = reinterpret_cast<decltype(Timeline)>(Node);
                    break;
                }
            }
            this->Semaphores.reset(new (std::nothrow) SemaphoreOp[Total]);
            if (!this->Semaphores)
            {
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            for (uint32_t I = 0; I < Total; ++I)
            {
                bool Wait = I < this->Waits;
                uint32_t Slot = Wait ? I : I - this->Waits;
                auto& Op = this->Semaphores[I];
                Op.Handle = Wait ? Info.pWaitSemaphores[Slot] :
                    Info.pSignalSemaphores[Slot];
                auto Object = FromHandle<VkSemaphore_T>(Op.Handle);
                if (!Object)
                {
                    return VK_ERROR_INITIALIZATION_FAILED;
                }
                if (!Object->Timeline)
                {
                    if (Wait)
                    {
                        ++this->BinaryWaits;
                    }
                    else
                    {
                        ++this->BinarySignals;
                    }
                    continue;
                }
                if (!Timeline)
                {
                    return VK_ERROR_INITIALIZATION_FAILED;
                }
                auto Values = Wait ? Timeline->pWaitSemaphoreValues :
                    Timeline->pSignalSemaphoreValues;
                auto Length = Wait ? Timeline->waitSemaphoreValueCount :
                    Timeline->signalSemaphoreValueCount;
                if (!Values || Length != (Wait ? this->Waits : this->Signals))
                {
                    return VK_ERROR_INITIALIZATION_FAILED;
                }
                Op.Value = Values[Slot];
            }
        }
        if (this->Count)
        {
            this->Buffers.reset(
                new (std::nothrow) VkCommandBuffer[this->Count]);
            if (!this->Buffers)
            {
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            ::memcpy(
                this->Buffers.get(),
                Info.pCommandBuffers,
                sizeof(VkCommandBuffer) * this->Count);
        }
        return VK_SUCCESS;
    }

    VkResult Run(VkQueue Queue)
    {
        auto Device = Queue->Device;
        if (!this->Started)
        {
            // Consume binary waits only when every dependency is satisfied.
            for (uint32_t I = 0; I < this->Waits; ++I)
            {
                auto const& Op = this->Semaphores[I];
                auto Object = FromHandle<VkSemaphore_T>(Op.Handle);
                if (Object->Value.load() < Op.Value)
                {
                    if (Object->Timeline)
                    {
                        Trace(
                            "Timeline blocked queue=%u wait=%llu",
                            Queue->Index,
                            Op.Value);
                    }
                    return VK_NOT_READY;
                }
            }
            for (uint32_t I = 0; I < this->Waits; ++I)
            {
                auto const& Op = this->Semaphores[I];
                if (FromHandle<VkSemaphore_T>(Op.Handle)->Timeline)
                {
                    Trace(
                        "Timeline queue=%u wait=%llu commands=%u",
                        Queue->Index,
                        Op.Value,
                        this->Count);
                }
                else if (ConsumeSemaphores(1, &Op.Handle) != VK_SUCCESS)
                {
                    return VK_ERROR_DEVICE_LOST;
                }
            }
            if (Device->QueueCount > 1)
            {
                Trace(
                    "Queue index=%u commands=%u wait=%u signal=%u",
                    Queue->Index,
                    this->Count,
                    this->Waits,
                    this->Signals);
            }
            this->Started = true;
        }
        bool Pending = false;
        for (; Index < Count; ++Index)
        {
            auto Buffer = Buffers[Index];
            auto Item = Stopped ? Stopped : Buffer->First;
            Stopped = nullptr;
            while (Item || Caller)
            {
                auto Call = Caller ? reinterpret_cast<Invocation*>(Caller + 1) :
                    nullptr;
                if (!Item)
                {
                    if (Call->Target->OneTime)
                    {
                        Call->Target->State = CommandState::Invalid;
                        Buffer->State = CommandState::Invalid;
                    }
                    Item = Caller->Next;
                    Caller = nullptr;
                    continue;
                }
                VkResult Result = VK_SUCCESS;
                switch (Item->Type)
                {
                case CommandType::Execute:
                {
                    auto Site = reinterpret_cast<Invocation*>(Item + 1);
                    auto Child = Site->Target;
                    if (Caller || !Child ||
                        Child->State != CommandState::Executable)
                    {
                        return VK_ERROR_INITIALIZATION_FAILED;
                    }
                    Trace("Execute secondary pass=%u simultaneous=%u",
                        Site->Frame ? 1u : 0u, Child->Simultaneous ? 1u : 0u);
                    Caller = Item;
                    Item = Child->First;
                    continue;
                }
                case CommandType::AttachmentClear:
                    Result = ::ClearInherited(*Item, Call);
                    Pending = true;
                    break;
                case CommandType::Query:
                {
                    if (Pending)
                    {
                        Result = Complete(Device->Native);
                        Pending = false;
                    }
                    if (Result == VK_SUCCESS)
                    {
                        auto Op = reinterpret_cast<QueryCommand*>(Item + 1);
                        Result = Op->Execute(Query);
                        Pending = Result == VK_SUCCESS && Op->Buffer &&
                            !Op->Buffer->Memory->HostVisible;
                    }
                    break;
                }
                case CommandType::Dispatch:
                {
                    auto const& State = *reinterpret_cast<
                        Yukari::ComputeState const*>(Item + 1);
                    VkDispatchIndirectCommand Groups = {
                        Item->X, Item->Y, Item->Z };
                    if (Item->Indirect)
                    {
                        Result = ::ReadDispatch(*Item, Groups);
                        if (Result != VK_SUCCESS || !Groups.x || !Groups.y ||
                            !Groups.z)
                        {
                            break;
                        }
                    }
                    bool Chain = false;
                    auto Tail = Item->LocalDependencies(&Chain);
                    auto Selected = Item->Pipeline;
                    Yukari::ComputeBindings Bindings;
                    for (;;)
                    {
                        auto const& Pipeline = *Selected;
                        Bindings.Base = State.Base;
                        Bindings.Chain = Chain;
                        Bindings.Info.Groups[0] = Groups.x;
                        Bindings.Info.Groups[1] = Groups.y;
                        Bindings.Info.Groups[2] = Groups.z;
                        Result = Yukari::GetComputeBindings(
                            Device->Native,
                            Pipeline,
                            State,
                            Bindings);
                        if (Result == VK_NOT_READY && Pipeline.Replay)
                        {
                            Trace("SM5 overlapping UAV views: GPU replay");
                            Selected = Pipeline.Replay.get();
                            Bindings = {};
                            continue;
                        }
                        if (Result != VK_SUCCESS)
                        {
                            break;
                        }
                        if (Pipeline.CaptureIndex != UINT32_MAX)
                        {
                            Yukari::Trace("Compute capture=%u groups=%u,%u,%u "
                                "local=%u,%u,%u phases=%u", Pipeline.CaptureIndex,
                                Groups.x, Groups.y, Groups.z,
                                Pipeline.LocalSizeX, Pipeline.LocalSizeY,
                                Pipeline.LocalSizeZ,
                                Pipeline.GroupPhases ? 1u : 0u);
                        }
                        Result = ::RunDispatch(
                            Device->Native,
                            Pipeline,
                            Bindings);
                        if (Result != VK_NOT_READY || !Pipeline.Paired)
                        {
                            break;
                        }
                        Trace("Storage partition rejected");
                        Selected = Pipeline.Replay.get();
                        Bindings = {};
                    }
                    if (Result == VK_SUCCESS &&
                        (Selected->ImageOutput || Selected->WordImages))
                    {
                        Result = Yukari::PublishStorageImages(*Selected, State);
                    }
                    ++Dispatches;
                    // Resident copies and the following compute reads use
                    // the same immediate context. Do not let a queue signal
                    // or host operation overtake the last native write.
                    Pending = !Selected->Storage || Bindings.Output.Resident;
                    if (Bindings.Output.Resident && Result == VK_SUCCESS)
                    {
                        Item = Tail;
                    }
                    break;
                }
                case CommandType::Transfer:
                    // Only a visible destination has a staging completion.
                    // Local transfers drain at the next barrier or submission.
                    Result = Item->Transfer.Execute(Device->Native);
                    Pending = !Item->Transfer.Destination->HostVisible;
                    if (Pending && Result == VK_SUCCESS &&
                        Item->Transfer.Source &&
                        !Item->Transfer.Source->HostVisible)
                    {
                        Item = Item->LocalDependencies();
                    }
                    break;
                case CommandType::ViewCopy:
                    Result = Yukari::CopyView(*Item->Image, *Item->Peer,
                        Item->X);
                    Pending = false;
                    break;
                case CommandType::Draw:
                {
                    DrawBatch Batch;
                    DrawBatch* Run = nullptr;
                    for (;;)
                    {
                        bool More = !Call && !Query.Active &&
                            ::ContinueDraws(*Item);
                        if (More)
                        {
                            Run = &Batch;
                        }
                        Result = ::RunDraw(Device, *Item, Call, Query, Run);
                        if (Result != VK_SUCCESS || !More)
                        {
                            break;
                        }
                        Item = Item->Next;
                    }
                    if (Batch.Bound)
                    {
                        EndDrawBatch(Device->Native);
                    }
                    Pending = true;
                    break;
                }
                case CommandType::Clear:
                {
                    if (Item->Layout != VK_IMAGE_LAYOUT_UNDEFINED &&
                        !Item->Image->Matches(Item->X, Item->Layout,
                            Item->Aspects, Item->StencilLayout))
                    {
                        Result = VK_ERROR_DEVICE_LOST;
                        break;
                    }
                    Result = Yukari::ClearRegion(*Item->Image, Item->X,
                        Item->Slice, Item->Area, Item->Aspects, Item->Clear);
                    if (Result != VK_SUCCESS)
                    {
                        break;
                    }
                    Pending = true;
                    if (Item->Image->Linear)
                    {
                        Yukari::ImageCopy Read;
                        Read.Read = true;
                        Read.Image = Item->Image;
                        Read.Memory = Read.Image->Memory;
                        Read.Offset = Read.Image->Offset;
                        Read.Region.extent = Read.Image->Size;
                        Read.Pitch = Read.Image->Size.width * Read.Image->Bytes();
                        // The clear is newer than coherent host contents.
                        Result = Yukari::TransferImagePixels(Read);
                        Pending = false;
                    }
                    break;
                }
                case CommandType::Blit:
                {
                    auto Blit = reinterpret_cast<Yukari::Blit const*>(Item + 1);
                    auto From = Blit->Region.srcSubresource.mipLevel;
                    auto To = Blit->Region.dstSubresource.mipLevel;
                    auto Aspects = Blit->Region.srcSubresource.aspectMask;
                    Result = Blit->Source->Matches(From, Item->Old, Aspects) &&
                        Blit->Target->Matches(To, Item->Layout, Aspects) ?
                        Yukari::BlitImage(*Blit) : VK_ERROR_DEVICE_LOST;
                    if (Result == VK_SUCCESS)
                    {
                        if (Blit->Source->Stencil())
                        {
                            Yukari::Trace("Depth stencil blit aspects=%u",
                                Blit->Region.srcSubresource.aspectMask);
                        }
                        Yukari::Trace("Image blit complete srcMip=%u dstMip=%u",
                            From, To);
                    }
                    Pending = false;
                    break;
                }
                case CommandType::Resolve:
                case CommandType::TextureCopy:
                {
                    auto Copy = reinterpret_cast<Yukari::TextureCopy const*>(
                        Item + 1);
                    auto Level = Copy->Region.srcSubresource.mipLevel;
                    auto Destination = Copy->Region.dstSubresource.mipLevel;
                    if ((Item->Old != VK_IMAGE_LAYOUT_UNDEFINED &&
                        !Copy->Source->Matches(Level, Item->Old,
                            Copy->Region.srcSubresource.aspectMask,
                            Item->OldStencil)) ||
                        (Item->Layout != VK_IMAGE_LAYOUT_UNDEFINED &&
                            !Copy->Target->Matches(Destination, Item->Layout,
                                Copy->Region.dstSubresource.aspectMask,
                                Item->StencilLayout)))
                    {
                        Result = VK_ERROR_DEVICE_LOST;
                        break;
                    }
                    Result = Item->Type == CommandType::Resolve ?
                        Yukari::ResolveImage(*Copy) :
                        Yukari::CopyTexture(*Copy);
                    if (Result == VK_SUCCESS &&
                        Copy->Source->Volume != Copy->Target->Volume)
                    {
                        auto const& Region = Copy->Region;
                        Yukari::Trace("Slice copy from3D=%u z=%d mip=%u,%u "
                            "size=%ux%u", Copy->Source->Volume ? 1u : 0u,
                            Copy->Source->Volume ? Region.srcOffset.z :
                                Region.dstOffset.z,
                            Level, Destination, Region.extent.width,
                            Region.extent.height);
                    }
                    if (Result == VK_SUCCESS && Copy->Source->Depth() &&
                        Item->Type == CommandType::TextureCopy)
                    {
                        Yukari::Trace("Depth copy format=%u srcMip=%u "
                            "dstMip=%u", Copy->Source->Format, Level,
                            Destination);
                    }
                    Pending = false;
                    break;
                }
                case CommandType::ImageCopy:
                {
                    auto Copy = reinterpret_cast<Yukari::ImageCopy const*>(
                        Item + 1);
                    auto Aspect = Copy->Stencil ? VK_IMAGE_ASPECT_STENCIL_BIT :
                        Copy->Image->Depth() ? VK_IMAGE_ASPECT_DEPTH_BIT :
                        VK_IMAGE_ASPECT_COLOR_BIT;
                    Result = Copy->Image->Matches(
                        Copy->Level,
                        Item->Layout,
                        Aspect) ?
                        Yukari::CopyImage(*Copy) : VK_ERROR_DEVICE_LOST;
                    if (Result == VK_SUCCESS && Copy->Read)
                    {
                        Trace(
                            "Image to buffer format=%u aspect=%u mip=%u "
                            "size=%ux%u pitch=%u",
                            static_cast<uint32_t>(Copy->Image->Format),
                            Aspect,
                            Copy->Level,
                            Copy->Region.extent.width,
                            Copy->Region.extent.height,
                            Copy->Pitch);
                    }
                    Pending = false;
                    break;
                }
                case CommandType::Transition:
                case CommandType::SetEvent:
                case CommandType::ResetEvent:
                case CommandType::WaitEvent:
                case CommandType::Barrier:
                    if (Pending)
                    {
                        Result = Yukari::Complete(Device->Native);
                        Pending = false;
                    }
                    if (Result != VK_SUCCESS)
                    {
                        break;
                    }
                    if (Item->Type == CommandType::Transition)
                    {
                        if (Item->Y)
                        {
                            if (!Item->AcquireReadLayers())
                            {
                                Result = VK_ERROR_DEVICE_LOST;
                            }
                            break;
                        }
                        if (Item->Old != VK_IMAGE_LAYOUT_UNDEFINED &&
                            !Item->Image->Matches(Item->X, Item->Old,
                                Item->Aspects))
                        {
                            auto Image = Item->Image;
                            auto Current =
                                Item->Aspects == VK_IMAGE_ASPECT_STENCIL_BIT ?
                                Image->StencilLayouts : Image->Layouts;
                            Trace(
                                "Layout mismatch mip=%u expected=%u "
                                "current=%u new=%u format=%u aspect=%u",
                                Item->X,
                                Item->Old,
                                Current[Item->X],
                                Item->Layout,
                                Image->Format,
                                Item->Aspects);
                            Result = VK_ERROR_DEVICE_LOST;
                            break;
                        }
                        Item->Image->SetLayout(
                            Item->X,
                            Item->Layout,
                            Item->Aspects);
                        if (Item->Image->Stencil())
                        {
                            Trace("Depth stencil layout aspect=%u mip=%u "
                                "old=%u new=%u", Item->Aspects, Item->X,
                                Item->Old, Item->Layout);
                        }
                    }
                    else if (Item->Type == CommandType::WaitEvent)
                    {
                        if (!FromHandle<VkEvent_T>(Item->Event)->Set)
                        {
                            Stopped = Item;
                            Trace("Event wait suspended");
                            return VK_NOT_READY;
                        }
                        Trace("Event wait satisfied");
                    }
                    else if (Item->Event)
                    {
                        FromHandle<VkEvent_T>(Item->Event)->Set =
                            Item->Type == CommandType::SetEvent;
                        Trace("Event set=%u",
                            Item->Type == CommandType::SetEvent ? 1u : 0u);
                    }
                    break;
                }
                if (Result != VK_SUCCESS)
                {
                    Trace("Command failed type=%u result=%d",
                        static_cast<uint32_t>(Item->Type), Result);
                    return VK_ERROR_DEVICE_LOST;
                }
                // A later command may have done no native work. Never
                // lose the completion obligation for outstanding counters.
                Pending |= Device->Native.Workspace.Pending != 0;
                Item = Item->Next;
            }
            if (Buffer->OneTime)
            {
                Buffer->State = CommandState::Invalid;
            }
        }
        if (Pending && Complete(Device->Native) != VK_SUCCESS)
        {
            return VK_ERROR_DEVICE_LOST;
        }
        for (uint32_t N = 0; N < this->Signals; ++N)
        {
            auto const& Op = this->Semaphores[this->Waits + N];
            auto Object = FromHandle<VkSemaphore_T>(Op.Handle);
            if (Object->Timeline)
            {
                if (SignalTimeline(Device, *Object, Op.Value) != VK_SUCCESS)
                {
                    return VK_ERROR_DEVICE_LOST;
                }
                Trace(
                    "Timeline queue=%u signal=%llu commands=%u",
                    Queue->Index,
                    Op.Value,
                    this->Count);
            }
            else if (SignalSemaphore(Op.Handle) != VK_SUCCESS)
            {
                return VK_ERROR_DEVICE_LOST;
            }
        }
        if (Dispatches)
        {
            Trace("Compute submit complete dispatches=%u", Dispatches);
        }
        if (this->BinaryWaits || this->BinarySignals)
        {
            Trace(
                "Binary wait=%u signal=%u",
                this->BinaryWaits,
                this->BinarySignals);
        }
        if (this->Fence)
        {
            FromHandle<VkFence_T>(this->Fence)->Signaled = true;
            if (this->BinaryWaits != this->Waits ||
                this->BinarySignals != this->Signals)
            {
                Trace("Timeline fence queue=%u", Queue->Index);
            }
        }
        return VK_SUCCESS;
    }
};

static void FreeWork(Yukari::QueueWork* Work)
{
    while (Work)
    {
        auto Next = Work->Next;
        delete Work;
        Work = Next;
    }
}

void Yukari::DropWork(VkDevice Device)
{
    for (uint32_t I = 0; I < Device->QueueCount; ++I)
    {
        auto& Queue = Device->Queues[I];
        ::FreeWork(Queue.First);
        Queue.First = Queue.Last = nullptr;
        Queue.Pending = false;
    }
}

// Called with the native submission gate held. Signals can unblock another
// queue; a blocked queue never overtakes its own oldest unfinished job.
VkResult Yukari::Resume(VkDevice Device)
{
    bool Progress;
    do
    {
        Progress = false;
        for (uint32_t I = 0; I < Device->QueueCount; ++I)
        {
            auto& Queue = Device->Queues[I];
            if (auto Work = Queue.First)
            {
                auto Status = Work->Run(&Queue);
                if (Status == VK_NOT_READY)
                {
                    continue;
                }
                if (Status != VK_SUCCESS)
                {
                    Device->Lost = true;
                    DropWork(Device);
                    return Status;
                }
                Queue.First = Work->Next;
                if (!Queue.First)
                {
                    Queue.Last = nullptr;
                    Queue.Pending = false;
                }
                delete Work;
                Progress = true;
            }
        }
    } while (Progress);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit(
    VkQueue queue,
    uint32_t submitCount,
    VkSubmitInfo const* pSubmits,
    VkFence fence)
{
    VkDevice Device = queue->Device;
    Yukari::Submission Lock(queue);
    if (Device->Lost)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    Yukari::QueueWork* First = nullptr;
    Yukari::QueueWork* Last = nullptr;
    VkSubmitInfo Empty = {};
    for (uint32_t Index = 0; Index < (submitCount ? submitCount : 1); ++Index)
    {
        auto const& Info = submitCount ? pSubmits[Index] : Empty;
        for (uint32_t N = 0; N < Info.commandBufferCount; ++N)
        {
            auto Buffer = Info.pCommandBuffers[N];
            if (!Buffer || Buffer->Secondary ||
                Buffer->Pool->Device != Device ||
                Buffer->State != CommandState::Executable)
            {
                ::FreeWork(First);
                return VK_ERROR_INITIALIZATION_FAILED;
            }
        }
        auto Work = new (std::nothrow) Yukari::QueueWork();
        auto Status = Work ? Work->Initialize(Info) :
            VK_ERROR_OUT_OF_HOST_MEMORY;
        if (Status != VK_SUCCESS)
        {
            delete Work;
            ::FreeWork(First);
            return Status;
        }
        (Last ? Last->Next : First) = Work;
        Last = Work;
    }
    Last->Fence = fence;
    (queue->Last ? queue->Last->Next : queue->First) = First;
    queue->Last = Last;
    queue->Pending = true;
    auto Result = Yukari::Resume(Device);
    if (Result == VK_SUCCESS && Device->QueueCount > 1 && !queue->Pending)
    {
        Yukari::Trace("Queue index=%u drained=%u fence=%u", queue->Index,
            submitCount, fence ? 1u : 0u);
    }
    return Result;
}
