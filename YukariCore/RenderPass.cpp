/*
 * PROJECT:    Yukari
 * FILE:       RenderPass.cpp
 * PURPOSE:    Independent subpasses with color and depth attachments
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"

VKAPI_ATTR VkResult VKAPI_CALL vkCreateRenderPass(
    VkDevice device,
    VkRenderPassCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkRenderPass* pRenderPass)
{
    UNREFERENCED_PARAMETER(device);
    *pRenderPass = VK_NULL_HANDLE;
    auto Count = pCreateInfo->attachmentCount;
    auto Steps = pCreateInfo->subpassCount;
    if (pCreateInfo->flags || !Steps || Steps > VkRenderPass_T::MaxPhases ||
        Count > VkRenderPass_T::MaxAttachments)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    // A feedback input must use a snapshot, never the bound RTV or DSV.
    for (uint32_t N = 0; N < Count; ++N)
    {
        auto const& Item = pCreateInfo->pAttachments[N];
        if (Item.flags || (Item.samples != VK_SAMPLE_COUNT_1_BIT &&
            Item.samples != VK_SAMPLE_COUNT_4_BIT) ||
            Yukari::NativeFormat(Item.format) == DXGI_FORMAT_UNKNOWN)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
    }
    for (uint32_t N = 0; N < Steps; ++N)
    {
        auto const& Step = pCreateInfo->pSubpasses[N];
        if (Step.flags ||
            Step.inputAttachmentCount > Yukari::InputAttachments ||
            Step.pipelineBindPoint != VK_PIPELINE_BIND_POINT_GRAPHICS ||
            Step.colorAttachmentCount > Yukari::ColorSlots)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        for (uint32_t K = 0; K < Step.colorAttachmentCount; ++K)
        {
            if (!Step.pResolveAttachments ||
                Step.pResolveAttachments[K].attachment == VK_ATTACHMENT_UNUSED)
            {
                continue;
            }
            auto A = Step.pColorAttachments[K].attachment;
            auto B = Step.pResolveAttachments[K].attachment;
            auto Items = pCreateInfo->pAttachments;
            if (A >= Count || B >= Count ||
                Items[A].format != Items[B].format ||
                Items[A].samples != VK_SAMPLE_COUNT_4_BIT ||
                Items[B].samples != VK_SAMPLE_COUNT_1_BIT)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
        }
    }
    using Phase = VkRenderPass_T::Phase;
    static_assert(alignof(Phase) == alignof(VkAttachmentDescription));
    auto Pass = Yukari::Allocate<VkRenderPass_T>(pAllocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, Steps * sizeof(Phase) +
            Count * sizeof(VkAttachmentDescription));
    if (!Pass)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Pass->Count = Count;
    Pass->PhaseCount = Steps;
    Pass->Phases = ::new (Pass + 1) Phase[Steps];
    Pass->Attachments = ::new (Pass->Phases + Steps)
        VkAttachmentDescription[Count];
    for (uint32_t N = 0; N < Count; ++N)
    {
        Pass->Attachments[N] = pCreateInfo->pAttachments[N];
    }
    // Track actual first and last use. Preserved attachments retain the
    // same native storage across intervening subpasses.
    Phase* Last[VkRenderPass_T::MaxAttachments] = {};
    uint32_t Slot[VkRenderPass_T::MaxAttachments] = {};
    for (uint32_t N = 0; N < Steps; ++N)
    {
        auto const& Step = pCreateInfo->pSubpasses[N];
        auto& Part = Pass->Phases[N];
        Part.Index = N;
        for (auto& Resolve : Part.Resolves)
        {
            Resolve.attachment = VK_ATTACHMENT_UNUSED;
        }
        Part.ColorCount = Step.colorAttachmentCount;
        for (uint32_t K = 0; K < Part.ColorCount; ++K)
        {
            auto& Output = K ? Part.More[K - 1] : Part.Color;
            Output = Step.pColorAttachments[K];
            if (Step.pResolveAttachments)
            {
                Part.Resolves[K] = Step.pResolveAttachments[K];
            }
        }
        if (Step.pDepthStencilAttachment)
        {
            Part.Depth = *Step.pDepthStencilAttachment;
        }
        Part.InputCount = Step.inputAttachmentCount;
        for (uint32_t K = 0; K < Part.InputCount; ++K)
        {
            Part.Inputs[K] = Step.pInputAttachments[K];
        }
        for (uint32_t K = 0; K < Part.FirstInput + Part.InputCount; ++K)
        {
            auto Ref = Part.Ref(K);
            auto I = Ref.attachment;
            if (I == VK_ATTACHMENT_UNUSED)
            {
                continue;
            }
            if (I >= Count || (K < Part.FirstInput &&
                (K == Yukari::ColorSlots) !=
                    Yukari::IsDepthFormat(Pass->Attachments[I].format)))
            {
                Yukari::Free(Pass, pAllocator);
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            auto Prior = Last[I];
            auto Before = Slot[I];
            if (Prior == &Part)
            {
                if (K < Part.FirstInput ||
                    Part.Ref(Before).layout != Ref.layout)
                {
                    Yukari::Free(Pass, pAllocator);
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                if (Before < Part.FirstInput)
                {
                    Part.Feedback |= 1u << (K - Part.FirstInput);
                }
                continue;
            }
            auto Bit = 1u << K;
            Part.Active |= Bit;
            Part.Last |= Bit;
            if (Prior)
            {
                Part.Previous[K] = Prior->Ref(Before).layout;
                Prior->Last &= ~(1u << Before);
            }
            else
            {
                Part.Previous[K] = Pass->Attachments[I].initialLayout;
                Part.First |= Bit;
            }
            Last[I] = &Part;
            Slot[I] = K;
        }
    }
    for (uint32_t I = 0; I < Count; ++I)
    {
        Pass->Unused[I] = !Last[I];
    }
    *pRenderPass = Yukari::ToHandle<VkRenderPass>(Pass);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyRenderPass(
    VkDevice device,
    VkRenderPass renderPass,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(Yukari::FromHandle<VkRenderPass_T>(renderPass), pAllocator);
}

VKAPI_ATTR void VKAPI_CALL vkGetRenderAreaGranularity(
    VkDevice device,
    VkRenderPass renderPass,
    VkExtent2D* pGranularity)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(renderPass);
    *pGranularity = { 1, 1 };
}

// Keep the selected view alive without changing the image's base view.
// Layout transitions must still refer to the original layer and mip.
VkResult VkFramebuffer_T::Attachment::Select(VkImage_T* Source, uint32_t Mip,
    uint32_t Plane)
{
    this->Image = Source;
    this->Level = Mip;
    this->Slice = Plane;
    if (Mip || Plane != UINT32_MAX)
    {
        return Yukari::CreateAttachment(*Source, Mip, this->View, Plane);
    }
    this->View = Source->Target;
    return this->View ? VK_SUCCESS : VK_ERROR_FEATURE_NOT_PRESENT;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateFramebuffer(
    VkDevice device,
    VkFramebufferCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkFramebuffer* pFramebuffer)
{
    *pFramebuffer = VK_NULL_HANDLE;
    auto Pass = Yukari::FromHandle<VkRenderPass_T>(pCreateInfo->renderPass);
    auto Layers = pCreateInfo->layers;
    if (pCreateInfo->flags || !Layers || Layers > Yukari::MaxLayers ||
        !pCreateInfo->width || !pCreateInfo->height ||
        pCreateInfo->attachmentCount != Pass->Count ||
        pCreateInfo->width > Yukari::MaxExtent ||
        pCreateInfo->height > Yukari::MaxExtent)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    using Target = VkFramebuffer_T::Attachment;
    static_assert(alignof(VkFramebuffer_T) >= alignof(Target));
    auto Slots = Pass->Count * Layers;
    auto Frame = Yukari::Allocate<VkFramebuffer_T>(pAllocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, Slots * sizeof(Target));
    if (!Frame)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Frame->Device = device;
    Frame->Size = { pCreateInfo->width, pCreateInfo->height };
    Frame->Targets = ::new (Frame + 1) Target[Slots];
    Frame->Count = Pass->Count;
    Frame->Layers = Layers;
    for (uint32_t Index = 0; Index < Pass->Count; ++Index)
    {
        auto View = Yukari::FromHandle<VkImageView_T>(
            pCreateInfo->pAttachments[Index]);
        auto Image = View->Source()->Depth() ? View->Source() : View->Image;
        auto Size = Image->Extent(View->Base);
        if (!Image->Target || Image->Device != device || View->Count != 1 ||
            Image->Format != Pass->Attachments[Index].format ||
            Image->Samples != Pass->Attachments[Index].samples ||
            View->Layers < Layers || View->Type == VK_IMAGE_VIEW_TYPE_3D ||
            Size.width < Frame->Size.width ||
            Size.height < Frame->Size.height)
        {
            Yukari::Free(Frame, pAllocator);
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        for (uint32_t N = 0; N < Layers; ++N)
        {
            auto& Item = Frame->At(Index, N);
            auto Plane = Image->Volume ? View->FirstLayer + N : UINT32_MAX;
            auto From = Image->Volume ? Image : Image->Layer(N);
            if (!Image->Depth() && View->Original)
            {
                Item.Original = View->Original->Layer(N);
            }
            VkResult Result = Item.Select(From, View->Base, Plane);
            if (Result != VK_SUCCESS)
            {
                Yukari::Free(Frame, pAllocator);
                return Result;
            }
        }
        Yukari::Trace("Framebuffer format=%u mip=%u size=%ux%u",
            Image->Format, View->Base, Size.width, Size.height);
        Yukari::Trace("Frame extent=%ux%u first=%u layers=%u volume=%u",
            Frame->Size.width, Frame->Size.height, View->FirstLayer, Layers,
            Image->Volume ? 1u : 0u);
    }
    *pFramebuffer = Yukari::ToHandle<VkFramebuffer>(Frame);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyFramebuffer(
    VkDevice device,
    VkFramebuffer framebuffer,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(Yukari::FromHandle<VkFramebuffer_T>(framebuffer), pAllocator);
}
