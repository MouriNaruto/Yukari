/*
 * PROJECT:    Yukari
 * FILE:       RenderPass.cpp
 * PURPOSE:    Independent subpasses with color and depth attachments
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include <bit>
#include <type_traits>

// Keep the lifetime of a view independent of the first and last use of
// the same attachment by other views. A view-local dependency is ordered
// by finishing the entire producing subpass before the consuming one.
static void TrackUses(VkRenderPass_T& Pass, uint32_t Plane)
{
    VkRenderPass_T::Phase* Last[VkRenderPass_T::MaxAttachments] = {};
    uint32_t Slot[VkRenderPass_T::MaxAttachments] = {};
    for (uint32_t N = 0; N < Pass.PhaseCount; ++N)
    {
        auto& Part = Pass.Phases[N];
        if (Plane && !(Part.ViewMask & (1u << (Plane - 1))))
        {
            continue;
        }
        auto& Use = Pass.Use(N, Plane);
        Use.Last = Part.Active;
        for (auto Bits = Part.Active; Bits; Bits &= Bits - 1)
        {
            auto K = static_cast<uint32_t>(std::countr_zero(Bits));
            auto I = Part.Ref(K).attachment;
            if (auto Prior = Last[I])
            {
                Use.Previous[K] = Prior->Ref(Slot[I]).layout;
                Pass.Use(Prior->Index, Plane).Last &= ~(1u << Slot[I]);
            }
            else
            {
                Use.Previous[K] = Pass.Attachments[I].initialLayout;
                Use.First |= 1u << K;
            }
            Last[I] = &Part;
            Slot[I] = K;
        }
    }
}

template<typename Info>
static VkResult CreatePass(
    VkDevice device,
    Info const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkRenderPass* pRenderPass)
{
    *pRenderPass = VK_NULL_HANDLE;
    auto Count = pCreateInfo->attachmentCount;
    auto Steps = pCreateInfo->subpassCount;
    if (pCreateInfo->flags || !Steps || Steps > VkRenderPass_T::MaxPhases ||
        Count > VkRenderPass_T::MaxAttachments)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    VkRenderPassInputAttachmentAspectCreateInfo const* Aspects = nullptr;
    uint32_t Masks[VkRenderPass_T::MaxPhases] = {};
    if constexpr (std::is_same_v<Info, VkRenderPassCreateInfo>)
    {
        constexpr auto InputAspects =
            VK_STRUCTURE_TYPE_RENDER_PASS_INPUT_ATTACHMENT_ASPECT_CREATE_INFO;
        auto Next = static_cast<VkBaseInStructure const*>(pCreateInfo->pNext);
        for (; Next; Next = Next->pNext)
        {
            if (Next->sType == InputAspects)
            {
                Aspects = reinterpret_cast<decltype(Aspects)>(Next);
                continue;
            }
            if (Next->sType !=
                VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO)
            {
                continue;
            }
            using Views = VkRenderPassMultiviewCreateInfo;
            auto Multi = reinterpret_cast<Views const*>(Next);
            if (Multi->subpassCount && (Multi->subpassCount != Steps ||
                !Multi->pViewMasks))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            for (uint32_t N = 0; N < Multi->subpassCount; ++N)
            {
                Masks[N] = Multi->pViewMasks[N];
            }
        }
    }
    else
    {
        if (!device->RenderPass2 && Yukari::ApiVersion < VK_API_VERSION_1_2)
        {
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        }
        for (uint32_t N = 0; N < Steps; ++N)
        {
            Masks[N] = pCreateInfo->pSubpasses[N].viewMask;
        }
    }
    uint32_t Views = 0;
    for (uint32_t N = 0; N < Steps; ++N)
    {
        if ((Masks[N] == 0) != (Masks[0] == 0) ||
            (Masks[N] && !device->Multiview) ||
            (Masks[N] >> Yukari::MaxViews))
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        Views |= Masks[N];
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
    using Access = VkRenderPass_T::Access;
    static_assert(alignof(Phase) == alignof(VkAttachmentDescription));
    static_assert(alignof(Phase) == alignof(Access));
    uint32_t Planes = 1 + std::bit_width(Views);
    auto Pass = Yukari::Allocate<VkRenderPass_T>(pAllocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, Steps * sizeof(Phase) +
            Steps * Planes * sizeof(Access) +
            Count * sizeof(VkAttachmentDescription));
    if (!Pass)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Pass->Count = Count;
    Pass->PhaseCount = Steps;
    Pass->ViewMask = Views;
    Pass->Phases = ::new (Pass + 1) Phase[Steps];
    Pass->Uses = ::new (Pass->Phases + Steps) Access[Steps * Planes];
    Pass->Attachments = ::new (Pass->Uses + Steps * Planes)
        VkAttachmentDescription[Count];
    for (uint32_t N = 0; N < Count; ++N)
    {
        auto const& From = pCreateInfo->pAttachments[N];
        auto& To = Pass->Attachments[N];
        To.flags = From.flags;
        To.format = From.format;
        To.samples = From.samples;
        To.loadOp = From.loadOp;
        To.storeOp = From.storeOp;
        To.stencilLoadOp = From.stencilLoadOp;
        To.stencilStoreOp = From.stencilStoreOp;
        To.initialLayout = From.initialLayout;
        To.finalLayout = From.finalLayout;
    }
    auto Reference = [](auto const& Ref) -> VkAttachmentReference
    {
        return { Ref.attachment, Ref.layout };
    };
    for (uint32_t N = 0; N < Steps; ++N)
    {
        auto const& Step = pCreateInfo->pSubpasses[N];
        auto& Part = Pass->Phases[N];
        Part.Index = N;
        Part.ViewMask = Masks[N];
        for (auto& Resolve : Part.Resolves)
        {
            Resolve.attachment = VK_ATTACHMENT_UNUSED;
        }
        Part.ColorCount = Step.colorAttachmentCount;
        for (uint32_t K = 0; K < Part.ColorCount; ++K)
        {
            auto& Output = K ? Part.More[K - 1] : Part.Color;
            Output = Reference(Step.pColorAttachments[K]);
            if (Step.pResolveAttachments)
            {
                Part.Resolves[K] = Reference(Step.pResolveAttachments[K]);
            }
        }
        if (Step.pDepthStencilAttachment)
        {
            Part.Depth = Reference(*Step.pDepthStencilAttachment);
        }
        Part.InputCount = Step.inputAttachmentCount;
        for (uint32_t K = 0; K < Part.InputCount; ++K)
        {
            auto const& Input = Step.pInputAttachments[K];
            Part.Inputs[K] = Reference(Input);
            if constexpr (std::is_same_v<Info, VkRenderPassCreateInfo2>)
            {
                Part.InputAspects[K] = Input.aspectMask;
            }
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
            uint32_t Before = 0;
            while (Before < K && Part.Ref(Before).attachment != I)
            {
                ++Before;
            }
            if (Before < K)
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
            Part.Active |= 1u << K;
            Pass->AttachmentViews[I] |= Masks[N] ? Masks[N] : 1u;
        }
    }
    if (Aspects)
    {
        for (uint32_t I = 0; I < Aspects->aspectReferenceCount; ++I)
        {
            auto const& Ref = Aspects->pAspectReferences[I];
            auto Index = Ref.inputAttachmentIndex;
            if (Ref.subpass >= Steps ||
                Index >= Pass->Phases[Ref.subpass].InputCount)
            {
                Yukari::Free(Pass, pAllocator);
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            Pass->Phases[Ref.subpass].InputAspects[Index] = Ref.aspectMask;
        }
    }
    for (uint32_t Plane = 0; Plane < Planes; ++Plane)
    {
        ::TrackUses(*Pass, Plane);
    }
    Yukari::Trace(
        "Render pass version=%u subpasses=%u views=0x%X",
        std::is_same_v<Info, VkRenderPassCreateInfo> ? 1u : 2u,
        Steps,
        Views);
    *pRenderPass = Yukari::ToHandle<VkRenderPass>(Pass);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateRenderPass(
    VkDevice device,
    VkRenderPassCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkRenderPass* pRenderPass)
{
    return ::CreatePass(device, pCreateInfo, pAllocator, pRenderPass);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateRenderPass2KHR(
    VkDevice device,
    VkRenderPassCreateInfo2 const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkRenderPass* pRenderPass)
{
    return ::CreatePass(device, pCreateInfo, pAllocator, pRenderPass);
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
    if (Pass->ViewMask)
    {
        if (Layers != 1)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        Layers = std::bit_width(Pass->ViewMask);
    }
    // A view may restrict the image's usage. A feedback attachment needs
    // both roles even when its second reference shares a layout transition.
    for (uint32_t N = 0; N < Pass->PhaseCount; ++N)
    {
        auto const& Phase = Pass->Phases[N];
        for (uint32_t K = 0; K < Phase.FirstInput + Phase.InputCount; ++K)
        {
            auto Index = Phase.Ref(K).attachment;
            if (Index == VK_ATTACHMENT_UNUSED)
            {
                continue;
            }
            auto View = Yukari::FromHandle<VkImageView_T>(
                pCreateInfo->pAttachments[Index]);
            auto Usage = K >= Phase.FirstInput ?
                VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT :
                K == Yukari::ColorSlots ?
                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT :
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            if (!(View->Usage & Usage))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
        }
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
    Frame->ViewMask = Pass->ViewMask;
    for (uint32_t Index = 0; Index < Pass->Count; ++Index)
    {
        auto View = Yukari::FromHandle<VkImageView_T>(
            pCreateInfo->pAttachments[Index]);
        auto Image = View->Source()->Depth() ? View->Source() : View->Image;
        auto Size = Image->Extent(View->Base);
        auto Required = Pass->ViewMask ?
            uint32_t(std::bit_width(Pass->AttachmentViews[Index])) : Layers;
        if (!Image->Target || Image->Device != device || View->Count != 1 ||
            Image->Format != Pass->Attachments[Index].format ||
            Image->Samples != Pass->Attachments[Index].samples ||
            View->Layers < Required || View->Type == VK_IMAGE_VIEW_TYPE_3D ||
            Size.width < Frame->Size.width ||
            Size.height < Frame->Size.height)
        {
            Yukari::Free(Frame, pAllocator);
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        for (uint32_t N = 0; N < Layers && N < View->Layers; ++N)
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
    if (!Frame->Count)
    {
        Yukari::Trace("Framebuffer attachments=0 size=%ux%u layers=%u",
            Frame->Size.width, Frame->Size.height, Layers);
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
