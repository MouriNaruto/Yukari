/*
 * PROJECT:    Yukari
 * FILE:       AttachmentViews.h
 * PURPOSE:    Equal-size native render targets for unequal Vulkan attachments
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "Graphics.h"

namespace Yukari
{
    // The output merger requires equal view extents. Preserve the Vulkan
    // image outside the framebuffer and use an independent GPU rectangle for
    // each incompatible target. Multisample transfers retain every plane.
    struct AttachmentViews
    {
        VkImage_T Images[ColorSlots];

        static bool Size(Draw const& Command, VkExtent2D& Common)
        {
            auto const& State = Command.State;
            if (State.Pipeline->Discard)
            {
                return false;
            }
            Common = State.Frame->Size;
            auto Depth = State.Pass->Depth.attachment;
            bool Found = Depth != VK_ATTACHMENT_UNUSED;
            if (Found)
            {
                auto& Target = State.Frame->Targets[Depth];
                Common = Target.Image->Extent(Target.Level);
            }
            for (uint32_t I = 0; I < State.Pass->ColorCount; ++I)
            {
                auto Index = State.Pass->Ref(I).attachment;
                if (Index == VK_ATTACHMENT_UNUSED)
                {
                    continue;
                }
                auto& Target = State.Frame->Targets[Index];
                auto Extent = Target.Image->Extent(Target.Level);
                if (Found && (Extent.width != Common.width ||
                    Extent.height != Common.height))
                {
                    if (Depth == VK_ATTACHMENT_UNUSED)
                    {
                        Common = State.Frame->Size;
                    }
                    return true;
                }
                Common = Extent;
                Found = true;
            }
            return false;
        }

        VkResult Transfer(Draw& Command, VkExtent2D Common, bool Store)
        {
            auto const& State = Command.State;
            for (uint32_t I = 0; I < State.Pass->ColorCount; ++I)
            {
                auto Index = State.Pass->Ref(I).attachment;
                if (Index == VK_ATTACHMENT_UNUSED)
                {
                    continue;
                }
                auto& Target = State.Frame->Targets[Index];
                auto Extent = Target.Image->Extent(Target.Level);
                if (Extent.width == Common.width &&
                    Extent.height == Common.height)
                {
                    continue;
                }
                auto& Plane = this->Images[I];
                if (!Store)
                {
                    Plane.Device = State.Frame->Device;
                    Plane.Format = Target.Image->Format;
                    Plane.Size = Common;
                    Plane.Samples = Target.Image->Samples;
                    Plane.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
                    auto Result = CreateTexture(Plane);
                    if (Result != VK_SUCCESS)
                    {
                        return Result;
                    }
                    Command.Colors[I] = Plane.Target.Get();
                }
                TextureCopy Copy;
                Copy.Source = Store ? &Plane : Target.Image;
                Copy.Target = Store ? Target.Image : &Plane;
                auto& Region = Copy.Region;
                auto& Ref = Store ? Region.dstSubresource :
                    Region.srcSubresource;
                Ref.mipLevel = Target.Level;
                if (Target.Image->Volume)
                {
                    auto& Origin = Store ? Region.dstOffset : Region.srcOffset;
                    Origin.z = static_cast<int32_t>(Target.Slice);
                }
                Region.extent = { State.Frame->Size.width,
                    State.Frame->Size.height, 1 };
                auto Status = Plane.Samples == VK_SAMPLE_COUNT_1_BIT ?
                    CopyRegion(Copy) : ResolveImage(Copy);
                if (Status != VK_SUCCESS)
                {
                    return Status;
                }
                Trace("Attachment rectangle slot=%u size=%ux%u store=%u", I,
                    Region.extent.width, Region.extent.height, Store ? 1u : 0u);
            }
            return VK_SUCCESS;
        }
    };
}
