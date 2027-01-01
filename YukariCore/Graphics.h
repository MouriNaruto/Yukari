/*
 * PROJECT:    Yukari
 * FILE:       Graphics.h
 * PURPOSE:    Textures, views and subpass draw state
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "YukariCore.h"
#include <bit>
#include <bitset>

namespace Yukari
{
    constexpr bool IsDepthFormat(VkFormat Format)
    {
        return Format == VK_FORMAT_D16_UNORM ||
            Format == VK_FORMAT_D32_SFLOAT ||
            Format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    }

    // These packed words have the same little-endian component order.
    // Keep the original VkFormat for feature and render pass checks.
    constexpr VkFormat Components(VkFormat Format)
    {
        switch (Format)
        {
        case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_A8B8G8R8_SNORM_PACK32:
            return VK_FORMAT_R8G8B8A8_SNORM;
        case VK_FORMAT_A8B8G8R8_UINT_PACK32:
            return VK_FORMAT_R8G8B8A8_UINT;
        case VK_FORMAT_A8B8G8R8_SINT_PACK32:
            return VK_FORMAT_R8G8B8A8_SINT;
        case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
            return VK_FORMAT_R8G8B8A8_SRGB;
        default:
            return Format;
        }
    }

    // FL10_0 cannot guarantee native rendering to these word layouts.
    // Zero denotes a native format, 1..3 select the SM4 conversion.
    constexpr uint32_t Packed16(VkFormat Format)
    {
        return Format == VK_FORMAT_R5G6B5_UNORM_PACK16 ? 1u :
            Format == VK_FORMAT_A1R5G5B5_UNORM_PACK16 ? 2u :
            Format == VK_FORMAT_B4G4R4A4_UNORM_PACK16 ? 3u : 0u;
    }

    constexpr bool Etc(VkFormat Format)
    {
        return Format >= VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK &&
            Format <= VK_FORMAT_EAC_R11G11_SNORM_BLOCK;
    }

    constexpr uint32_t EtcKind(VkFormat Format)
    {
        return Format - VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
    }

    constexpr bool SampleOnlyColor(VkFormat Format)
    {
        return Etc(Format) || Format == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    }

    constexpr bool BgraOrder(VkFormat Format)
    {
        return Format == VK_FORMAT_B8G8R8A8_UNORM ||
            Format == VK_FORMAT_B8G8R8A8_SRGB;
    }

    constexpr bool SignedStorage(VkFormat Format)
    {
        Format = Components(Format);
        return Format == VK_FORMAT_R8_SINT ||
            Format == VK_FORMAT_R8G8_SINT ||
            Format == VK_FORMAT_R16_SINT ||
            Format == VK_FORMAT_R16G16_SINT ||
            Format == VK_FORMAT_R8G8B8A8_SINT ||
            Format == VK_FORMAT_R16G16B16A16_SINT ||
            Format == VK_FORMAT_R32_SINT ||
            Format == VK_FORMAT_R32G32_SINT ||
            Format == VK_FORMAT_R32G32B32A32_SINT;
    }

    constexpr bool IntegerStorage(VkFormat Format)
    {
        Format = Components(Format);
        return SignedStorage(Format) ||
            Format == VK_FORMAT_R8_UINT ||
            Format == VK_FORMAT_R8G8_UINT ||
            Format == VK_FORMAT_R16_UINT ||
            Format == VK_FORMAT_R16G16_UINT ||
            Format == VK_FORMAT_A2B10G10R10_UINT_PACK32 ||
            Format == VK_FORMAT_R8G8B8A8_UINT ||
            Format == VK_FORMAT_R16G16B16A16_UINT ||
            Format == VK_FORMAT_R32_UINT ||
            Format == VK_FORMAT_R32G32_UINT ||
            Format == VK_FORMAT_R32G32B32A32_UINT;
    }

    constexpr bool FloatStorage(VkFormat Format)
    {
        return Format == VK_FORMAT_R32_SFLOAT ||
            Format == VK_FORMAT_R32G32_SFLOAT ||
            Format == VK_FORMAT_R32G32B32A32_SFLOAT;
    }

    // Typed sampling and vertex fetch do not imply a writable word codec.
    constexpr bool StorageImage(VkFormat Format)
    {
        switch (Format)
        {
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_R8G8B8A8_SNORM:
        case VK_FORMAT_R8G8B8A8_UINT:
        case VK_FORMAT_R8G8B8A8_SINT:
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
        case VK_FORMAT_R16G16B16A16_SFLOAT:
        case VK_FORMAT_R16G16B16A16_UINT:
        case VK_FORMAT_R16G16B16A16_SINT:
        case VK_FORMAT_R32_UINT:
        case VK_FORMAT_R32_SINT:
        case VK_FORMAT_R32G32_UINT:
        case VK_FORMAT_R32G32_SINT:
        case VK_FORMAT_R32G32B32A32_UINT:
        case VK_FORMAT_R32G32B32A32_SINT:
            return true;
        default:
            return FloatStorage(Format);
        }
    }

    constexpr bool StorageTexel(VkFormat Format)
    {
        return StorageImage(Components(Format));
    }

    constexpr uint32_t TexelBytes(VkFormat Format)
    {
        switch (Components(Format))
        {
        case VK_FORMAT_R8_UNORM:
        case VK_FORMAT_R8_SNORM:
        case VK_FORMAT_R8_UINT:
        case VK_FORMAT_R8_SINT:
            return 1;
        case VK_FORMAT_R8G8_UNORM:
        case VK_FORMAT_R8G8_SNORM:
        case VK_FORMAT_R8G8_UINT:
        case VK_FORMAT_R8G8_SINT:
        case VK_FORMAT_R16_UINT:
        case VK_FORMAT_R16_SINT:
        case VK_FORMAT_R16_SFLOAT:
            return 2;
        case VK_FORMAT_R32G32B32A32_UINT:
        case VK_FORMAT_R32G32B32A32_SINT:
        case VK_FORMAT_R32G32B32A32_SFLOAT:
            return 16;
        case VK_FORMAT_R32G32_UINT:
        case VK_FORMAT_R32G32_SINT:
        case VK_FORMAT_R32G32_SFLOAT:
        case VK_FORMAT_R16G16B16A16_UINT:
        case VK_FORMAT_R16G16B16A16_SINT:
        case VK_FORMAT_R16G16B16A16_SFLOAT:
        case VK_FORMAT_R16G16B16A16_UNORM:
            return 8;
        case VK_FORMAT_R16G16_SFLOAT:
        case VK_FORMAT_R16G16_UINT:
        case VK_FORMAT_R16G16_SINT:
        case VK_FORMAT_B8G8R8A8_UNORM:
        case VK_FORMAT_R8G8B8A8_SNORM:
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
        case VK_FORMAT_A2B10G10R10_UINT_PACK32:
        case VK_FORMAT_R8G8B8A8_UINT:
        case VK_FORMAT_R8G8B8A8_SINT:
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
        case VK_FORMAT_R32_UINT:
        case VK_FORMAT_R32_SINT:
        case VK_FORMAT_R32_SFLOAT:
            return 4;
        default:
            return 0;
        }
    }

    // Uncompressed color compatibility uses the Vulkan block size, not
    // the native texture size or the set of supported texel buffers.
    constexpr uint32_t ColorBytes(VkFormat Format)
    {
        if (Packed16(Format))
        {
            return 2;
        }
        if (Components(Format) == VK_FORMAT_R8G8B8A8_SRGB ||
            Format == VK_FORMAT_B8G8R8A8_SRGB ||
            Format == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32)
        {
            return 4;
        }
        return TexelBytes(Format);
    }

    // The native format table is a subset of the core format range.
    // Preserve both the set and the declared count for imageless binding.
    struct ViewFormats
    {
        uint32_t Count = 0;
        std::bitset<VK_FORMAT_EAC_R11G11_SNORM_BLOCK + 1> Allowed;

        bool Set(
            uint32_t FormatCount,
            VkFormat const* Formats);

        bool Contains(VkFormat Format) const
        {
            auto Index = static_cast<uint32_t>(Format);
            return Index < this->Allowed.size() && this->Allowed[Index];
        }
    };

    struct ImageOptions
    {
        ViewFormats Formats;
        VkImageUsageFlags DepthUsage = 0;
        VkImageUsageFlags StencilUsage = 0;

        VkResult Query(
            VkPhysicalDevice Device,
            VkFormat Format,
            VkImageType Type,
            VkImageTiling Tiling,
            VkImageUsageFlags Usage,
            VkImageCreateFlags Flags,
            void const* Chain,
            VkImageFormatProperties& Properties);
    };

    VkImageUsageFlags FormatUsage(
        VkPhysicalDevice PhysicalDevice,
        VkFormat Format,
        VkImageTiling Tiling);

    // Trace single-use probes on both query paths without logging every
    // combination in exhaustive image creation flag sweeps.
    constexpr bool TraceImageUsage(
        VkImageType Type,
        VkImageUsageFlags Usage,
        VkImageCreateFlags Flags)
    {
        return Type == VK_IMAGE_TYPE_2D &&
            std::has_single_bit(Usage) &&
            (!Flags || (Flags & VK_IMAGE_CREATE_EXTENDED_USAGE_BIT));
    }
}

struct VkImage_T
{
    VkDevice Device = nullptr;
    VkDeviceMemory_T* Memory = nullptr;
    uint32_t Offset = 0;
    VkFormat Format = VK_FORMAT_UNDEFINED;
    VkExtent2D Size = {};
    VkImageUsageFlags Usage = 0;
    VkImageCreateFlags Flags = 0;
    VkImageLayout Initial = VK_IMAGE_LAYOUT_UNDEFINED;
    VkSampleCountFlagBits Samples = VK_SAMPLE_COUNT_1_BIT;
    bool Linear = false;
    bool Volume = false;
    bool SliceViews = false;
    bool SingleRow = false;
    bool Cube = false;
    bool Mutable = false;
    uint32_t Slices = 1;
    uint32_t Levels = 1;
    uint32_t Layers = 1;
    Yukari::ImageOptions Options;
    VkImageLayout Layouts[13] = {};
    VkImageLayout StencilLayouts[13] = {};

    VkImageUsageFlags UsageFor(VkImageAspectFlags Aspects) const
    {
        if (!this->Stencil())
        {
            return this->Usage;
        }
        if (Aspects == VK_IMAGE_ASPECT_STENCIL_BIT)
        {
            return this->Options.StencilUsage;
        }
        return Aspects & VK_IMAGE_ASPECT_STENCIL_BIT ?
            this->Options.DepthUsage & this->Options.StencilUsage :
            this->Options.DepthUsage;
    }

    // Combined and per-aspect layout names can describe the same state.
    static VkImageLayout AspectLayout(
        VkImageLayout Layout,
        bool StencilPlane)
    {
        switch (Layout)
        {
        case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
            return StencilPlane ? VK_IMAGE_LAYOUT_STENCIL_ATTACHMENT_OPTIMAL :
                VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
            return StencilPlane ? VK_IMAGE_LAYOUT_STENCIL_READ_ONLY_OPTIMAL :
                VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
        case VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL:
            return StencilPlane ? VK_IMAGE_LAYOUT_STENCIL_ATTACHMENT_OPTIMAL :
                VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
        case VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL:
            return StencilPlane ? VK_IMAGE_LAYOUT_STENCIL_READ_ONLY_OPTIMAL :
                VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        default:
            return Layout;
        }
    }

    bool Matches(
        uint32_t Level,
        VkImageLayout Layout,
        VkImageAspectFlags Aspects,
        VkImageLayout StencilLayout = VK_IMAGE_LAYOUT_UNDEFINED) const
    {
        if (Aspects != VK_IMAGE_ASPECT_STENCIL_BIT &&
            AspectLayout(this->Layouts[Level], false) !=
                AspectLayout(Layout, false))
        {
            return false;
        }
        if (StencilLayout == VK_IMAGE_LAYOUT_UNDEFINED)
        {
            StencilLayout = Layout;
        }
        return !(Aspects & VK_IMAGE_ASPECT_STENCIL_BIT) ||
            (this->Stencil() &&
                AspectLayout(this->StencilLayouts[Level], true) ==
                    AspectLayout(StencilLayout, true));
    }

    void SetLayout(
        uint32_t Level,
        VkImageLayout Layout,
        VkImageAspectFlags Aspects)
    {
        if (Aspects != VK_IMAGE_ASPECT_STENCIL_BIT)
        {
            this->Layouts[Level] = Layout;
        }
        if (Aspects & VK_IMAGE_ASPECT_STENCIL_BIT)
        {
            this->StencilLayouts[Level] = Layout;
        }
    }

    // Alias handles own the backing together. All operations, including
    // barriers and typed views, use the same layer objects and mip layouts.
    std::shared_ptr<VkImage_T[]> Backing;

    static VkImage_T* Bound(VkImage Handle)
    {
        auto Image = Yukari::FromHandle<VkImage_T>(Handle);
        return Image && Image->Backing ? Image->Backing.get() : Image;
    }

    // Each slice has a true Texture2D, so a non-array view can be
    // sampled with a Texture2D SM4 instruction even at a nonzero slice.
    VkImage_T* Layer(uint32_t Index)
    {
        return reinterpret_cast<VkImage_T*>(
            reinterpret_cast<uint8_t*>(this) + Index * sizeof(VkImage_T));
    }

    VkExtent2D Extent(uint32_t Level) const
    {
        uint32_t Width = this->Size.width >> Level;
        uint32_t Height = this->Size.height >> Level;
        return { Width ? Width : 1u, Height ? Height : 1u };
    }

    uint32_t Planes(uint32_t Level) const
    {
        auto Count = this->Slices >> Level;
        return Count ? Count : 1u;
    }

    uint32_t Units(uint32_t Pixels) const
    {
        return Yukari::Etc(this->Format) ? (Pixels >> 2) +
            ((Pixels & 3) != 0) : Pixels;
    }

    VkExtent2D Footprint(uint32_t Level) const
    {
        auto Mip = this->Extent(Level);
        return { this->Units(Mip.width), this->Units(Mip.height) };
    }

    uint32_t MipOffset(uint32_t Level) const
    {
        uint32_t Result = this->Offset;
        for (uint32_t I = 0; I < Level; ++I)
        {
            auto Mip = this->Footprint(I);
            Result += Mip.width * Mip.height * this->Bytes() *
                this->Planes(I);
        }
        return Result;
    }

    Yukari::ComPtr<IUnknown> Texture;
    Yukari::ComPtr<IUnknown> Target;
    // Compressed mips are rounded to blocks independently. Keep the
    // original words on the GPU as well as the decoded sampling chain.
    Yukari::ComPtr<IUnknown> Blocks[13];

    bool EtcSrgb() const
    {
        return this->Format == VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK ||
            this->Format == VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK ||
            this->Format == VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK;
    }

    bool Depth() const
    {
        return Yukari::IsDepthFormat(this->Format);
    }

    bool Stencil() const
    {
        return this->Format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    }

    bool SharedExponent() const
    {
        return this->Format == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    }

    uint32_t Bytes() const
    {
        if (Yukari::Etc(this->Format))
        {
            auto Kind = Yukari::EtcKind(this->Format);
            return Kind == 4 || Kind == 5 || Kind >= 8 ? 16u : 8u;
        }
        if (this->Stencil())
        {
            return 8;
        }
        auto Unit = Yukari::ColorBytes(this->Format);
        return Unit ? Unit : this->Format == VK_FORMAT_D16_UNORM ? 2u : 4u;
    }
};

struct VkImageView_T
{
    // For a compatible reinterpretation, Image is a typed native peer;
    // layouts and Vulkan memory ownership remain with the original.
    VkImage_T* Image = nullptr;
    VkImage_T* Original = nullptr;
    VkImageUsageFlags Usage = 0;
    VkImageAspectFlags Aspects = 0;
    bool RawStencil = false;
    bool SamplePlanes = false;
    uint32_t Channels = 0;

    VkImage_T* Source() const
    {
        return this->Original ? this->Original : this->Image;
    }

    VkImageViewType Type = VK_IMAGE_VIEW_TYPE_2D;
    uint32_t FirstLayer = 0;
    uint32_t Layers = 1;
    uint32_t Base = 0;
    uint32_t Count = 0;
    Yukari::ComPtr<IUnknown> Array;
    Yukari::ComPtr<IUnknown> Sample;
};

struct VkSampler_T
{
    struct Parameters
    {
        uint32_t Modes = 0;
        float Bias = 0;
        float Minimum = 0;
        float Maximum = 0;
    } Point;

    bool Unnormalized = false;
    Yukari::ComPtr<IUnknown> State;
};

struct VkBufferView_T
{
    VkBuffer_T* Buffer = nullptr;
    uint32_t Offset = 0;
    uint32_t Bytes = 0;
    VkFormat Format = VK_FORMAT_UNDEFINED;
    bool Storage = false;
    Yukari::NativeBuffer Native;
    Yukari::ComPtr<IUnknown> View;
};

struct VkDescriptorSet_T
{
    YukariDescriptorLayout<true> Layout;
    VkDescriptorBufferInfo* Buffers = nullptr;
    VkDescriptorImageInfo* Images = nullptr;
    VkBufferView* Texels = nullptr;
    VkDescriptorSet_T* Next = nullptr;
};

struct VkRenderPass_T
{
    struct Phase
    {
        VkAttachmentReference Color = { VK_ATTACHMENT_UNUSED };
        VkAttachmentReference More[Yukari::ColorSlots - 1] = {};
        VkAttachmentReference Depth = { VK_ATTACHMENT_UNUSED };
        VkAttachmentReference Resolves[Yukari::ColorSlots] = {};
        VkAttachmentReference Inputs[Yukari::InputAttachments] = {};
        VkImageAspectFlags InputAspects[Yukari::InputAttachments] = {};
        static constexpr uint32_t FirstResolve = Yukari::ColorSlots + 1;
        static constexpr uint32_t DepthResolve = FirstResolve +
            Yukari::ColorSlots;
        static constexpr uint32_t FirstInput = DepthResolve + 1;
        static constexpr uint32_t Slots = FirstInput + Yukari::InputAttachments;
        VkAttachmentReference ResolveDepth = { VK_ATTACHMENT_UNUSED };
        VkImageAspectFlags ResolveAspects = 0;
        VkImageLayout StencilLayouts[Slots] = {};
        uint32_t ViewMask = 0;
        uint32_t ColorCount = 1;
        uint32_t InputCount = 0;
        uint32_t Index = 0;
        uint32_t Active = 0;
        uint32_t Feedback = 0;

        // Image stores use target zero; buffer stores append a record
        // after the application's only color attachment.
        bool CanRecordFragment(bool Image) const
        {
            return this->Depth.attachment == VK_ATTACHMENT_UNUSED &&
                (Image ? !this->ColorCount : this->ColorCount == 1 &&
                    this->Color.attachment != VK_ATTACHMENT_UNUSED);
        }

        VkAttachmentReference Ref(uint32_t N) const
        {
            if (N >= FirstInput)
            {
                return this->Inputs[N - FirstInput];
            }
            if (N == DepthResolve)
            {
                return this->ResolveDepth;
            }
            if (N >= FirstResolve)
            {
                return this->Resolves[N - FirstResolve];
            }
            if (N == Yukari::ColorSlots)
            {
                return this->Depth;
            }
            return N >= this->ColorCount ?
                VkAttachmentReference{ VK_ATTACHMENT_UNUSED } :
                N ? this->More[N - 1] : this->Color;
        }
    };

    // Plane zero tracks the whole attachment (including 3D mip layouts).
    // Additional planes track the lifetimes of individual multiview slices.
    struct Access
    {
        VkImageLayout Previous[Phase::Slots] = {};
        VkImageLayout PreviousStencil[Phase::Slots] = {};
        uint32_t First = 0;
        uint32_t Last = 0;
    };

    Access& Use(uint32_t PhaseIndex, uint32_t Plane)
    {
        return this->Uses[Plane * this->PhaseCount + PhaseIndex];
    }

    Access const& Use(uint32_t PhaseIndex, uint32_t Plane = 0) const
    {
        return this->Uses[Plane * this->PhaseCount + PhaseIndex];
    }

    static constexpr uint32_t MaxPhases = 256;
    static constexpr uint32_t MaxAttachments = 2 * MaxPhases;
    uint32_t Count = 0;
    uint32_t PhaseCount = 0;
    struct Description : VkAttachmentDescription
    {
        VkImageLayout StencilInitial;
        VkImageLayout StencilFinal;
    };
    Description* Attachments = nullptr;
    Phase* Phases = nullptr;
    Access* Uses = nullptr;
    uint32_t ViewMask = 0;
    uint32_t AttachmentViews[MaxAttachments] = {};
};

struct VkFramebuffer_T
{
    struct Attachment
    {
        VkImage_T* Image = nullptr;
        VkImage_T* Original = nullptr;
        uint32_t Level = 0;
        uint32_t Slice = UINT32_MAX;
        Yukari::ComPtr<IUnknown> View;

        VkResult Select(VkImage_T* Source, uint32_t Mip,
            uint32_t Plane = UINT32_MAX);
    };

    struct Requirement
    {
        Yukari::ViewFormats Formats;
        VkImageCreateFlags Flags = 0;
        VkImageUsageFlags Usage = 0;
        VkExtent2D Size = {};
        uint32_t Layers = 0;
    };

    // An imageless framebuffer owns requirements, not native targets.
    // Every recorded render pass owns its own immutable target selection.
    Requirement* Requirements = nullptr;
    VkFramebuffer_T* Next = nullptr;

    VkResult Bind(
        VkRenderPass Pass,
        void const* Chain,
        VkAllocationCallbacks const* Allocator,
        VkFramebuffer_T*& Bound) const;

    VkDevice Device = nullptr;
    VkExtent2D Size = {};
    Attachment Local[2];
    Attachment* Targets = this->Local;
    uint32_t Count = 0;
    uint32_t Layers = 1;
    uint32_t ViewMask = 0;

    // Non-multiview drawing uses layer zero. Otherwise use the actual
    // view bit, even when masks have gaps or change between subpasses.
    Attachment& At(uint32_t Index, uint32_t Layer)
    {
        return this->Targets[Layer * this->Count + Index];
    }

    ~VkFramebuffer_T()
    {
        if (this->Targets != this->Local)
        {
            for (uint32_t I = 0; I < this->Count * this->Layers; ++I)
            {
                this->Targets[I].~Attachment();
            }
        }
    }
};

namespace Yukari
{
    constexpr uint32_t MaxExtent = 4096;
    constexpr uint32_t MaxLayers = 256;
    constexpr uint32_t MaxVolume = 256;
    // b12 is stage-local: vertex base values and pixel blend constants.
    constexpr uint32_t BlendSlot = 12;
    constexpr uint32_t VertexBaseSlot = BlendSlot;
    static_assert(BlendSlot >= BindingCount && BlendSlot < PushSlot);
    constexpr uint32_t MaxTexels = 65536;
    // SM4 exposes 128 SRVs but only 16 samplers per stage.
    constexpr uint32_t FirstRead = SamplerSlots + ArrayTextures;
    constexpr uint32_t StorageSizeSlot = CheckpointSlot + 1;
    static_assert(StorageSizeSlot < FirstAttachment);
    static_assert(FirstRead + BindingCount <= PointSlot);
    static_assert(FirstTexture + SamplerSlots <= PointSlot && PointSlot < 128);

    template<typename Description>
    void SetBias(Description& Raster, float Constant, float Slope)
    {
        // FL10_0's constant is in integer depth units. Round to the nearest
        // representable unit and saturate before converting to an integer.
        double Rounded = double(Constant) + (Constant < 0 ? -0.5 : 0.5);
        Raster.DepthBias = !(Rounded == Rounded) ? 0 :
            Rounded >= INT32_MAX ? INT32_MAX : Rounded <= INT32_MIN ?
            INT32_MIN : static_cast<int32_t>(Rounded);
        Raster.SlopeScaledDepthBias = Slope;
    }

    struct GraphicsState
    {
        VkRenderPass_T::Phase const* Pass = nullptr;
        VkFramebuffer_T* Frame = nullptr;
        uint32_t ViewIndex = 0;

        VkFramebuffer_T::Attachment& Target(uint32_t Index) const
        {
            // Internal coverage and storage draws have their own single
            // target but still execute the application's current view.
            return this->Frame->At(Index,
                this->Frame->Layers == 1 ? 0 : this->ViewIndex);
        }

        VkRect2D Area = {};
        VkPipeline_T* Pipeline = nullptr;
        VkBuffer_T* Vertices[VertexSlots] = {};
        uint32_t Offsets[VertexSlots] = {};
        VkBuffer_T* Indices = nullptr;
        uint32_t IndexOffset = 0;
        uint32_t IndexBytes = 0;
        VkDescriptorSet_T* Descriptors[SetCount] = {};
        uint32_t Dynamic[SetCount][DynamicSlots] = {};
        VkViewport Viewport = {};
        bool ReverseY = false;
        VkRect2D Scissor = {};
        VkPolygonMode PolygonMode = VK_POLYGON_MODE_MAX_ENUM;
        float LineWidth = 1;
        float DepthBias[3] = {};
        float Blend[4] = {};
        float DepthBounds[2] = {};
        uint32_t CompareMask[2] = {};
        uint32_t WriteMask[2] = {};
        uint32_t Reference[2] = {};
        uint8_t VertexPush[PushBytes] = {};
        uint8_t FragmentPush[PushBytes] = {};
    };

    struct DrawBatch;

    struct Draw
    {
        GraphicsState State;
        DrawBatch* Batch = nullptr;
        VkRenderPass_T::Phase Phase;
        uint32_t Count = 0;
        uint32_t Instances = 0;
        uint32_t FirstInstance = 0;
        uint32_t First = 0;
        bool Indexed = false;
        bool SplitFaces = false;
        // Non-owning, valid only during the synchronous list draw.
        IUnknown* List = nullptr;
        IUnknown* Colors[ColorSlots] = {};
        IUnknown* FragmentTarget = nullptr;
        uint32_t const* FragmentExtent = nullptr;
        IUnknown* CoverageSource = nullptr;
        uint64_t* Samples = nullptr;
        uint32_t CoverageBit = 0;
        bool Blit = false;
        int32_t BaseVertex = 0;
    };

    struct IndexStream
    {
        ID3DBlob* Shader = nullptr;
        // One component widens a native IA stream. Two or three emit
        // list primitives from a typed SRV or from SV_VertexID alone.
        uint32_t Width = 1;
        uint32_t Count = 0;
        uint32_t First = 0;
        uint32_t Offset = 0;
        IUnknown* Source = nullptr;
        IUnknown* Constants = nullptr;
        IndexProgram* Program = nullptr;
    };

    VkResult StreamIndices(NativeDevice const& Native, IndexStream const& Plan,
        ComPtr<IUnknown>& Output);

    struct IndexInput
    {
        DXGI_FORMAT Format = DXGI_FORMAT_UNKNOWN;
        uint32_t Offset = 0;
        uint32_t First = 0;
        ID3DBlob* Widen = nullptr;

        VkResult Prepare(Draw const& Command);
    };

    // Both native APIs have separate face operations but shared masks.
    template<typename Face>
    void SetFace(Face& To, VkStencilOpState const& From)
    {
        using Op = decltype(To.StencilPassOp);
        using Compare = decltype(To.StencilFunc);
        To.StencilFailOp = static_cast<Op>(From.failOp + 1);
        To.StencilDepthFailOp = static_cast<Op>(From.depthFailOp + 1);
        To.StencilPassOp = static_cast<Op>(From.passOp + 1);
        To.StencilFunc = static_cast<Compare>(From.compareOp + 1);
    }

    template<typename Description>
    void SetStencil(Description& Ds, VkStencilOpState const& Front,
        VkStencilOpState const& Back)
    {
        Ds.StencilEnable = TRUE;
        Ds.StencilReadMask = static_cast<UINT8>(Front.compareMask);
        Ds.StencilWriteMask = static_cast<UINT8>(Front.writeMask);
        SetFace(Ds.FrontFace, Front);
        SetFace(Ds.BackFace, Back);
    }

    struct StageViews
    {
        ComPtr<IUnknown> Buffers[BindingCount];
        ComPtr<IUnknown> Views[FirstRead];
        ComPtr<IUnknown> Samplers[SamplerSlots];
        ComPtr<IUnknown> PointStates;
        bool Direct = true;

        template<
            typename Buffer,
            typename View,
            typename Sampler,
            typename Context>
        void Bind(
            Context* Device,
            bool Vertex,
            StageViews const* Previous) const
        {
            for (uint32_t I = 0; I < BindingCount; ++I)
            {
                auto Data = static_cast<Buffer*>(this->Buffers[I].Get());
                auto Old = Previous ? Previous->Buffers[I].Get() : nullptr;
                if (Data == Old)
                {
                    continue;
                }
                if (Vertex)
                {
                    Device->VSSetConstantBuffers(I, 1, &Data);
                }
                else
                {
                    Device->PSSetConstantBuffers(I, 1, &Data);
                }
            }
            for (uint32_t I = 0; I <= FirstRead; ++I)
            {
                bool Point = I == FirstRead;
                auto Slot = Point ? PointSlot : I;
                auto Data = static_cast<View*>(Point ? this->PointStates.Get() :
                    this->Views[I].Get());
                IUnknown* Old = nullptr;
                if (Previous)
                {
                    Old = Point ? Previous->PointStates.Get() :
                        Previous->Views[I].Get();
                }
                if (Data == Old)
                {
                    continue;
                }
                if (Vertex)
                {
                    Device->VSSetShaderResources(Slot, 1, &Data);
                }
                else
                {
                    Device->PSSetShaderResources(Slot, 1, &Data);
                }
            }
            for (uint32_t I = 0; I < SamplerSlots; ++I)
            {
                auto Data = static_cast<Sampler*>(this->Samplers[I].Get());
                auto Old = Previous ? Previous->Samplers[I].Get() : nullptr;
                if (Data == Old)
                {
                    continue;
                }
                if (Vertex)
                {
                    Device->VSSetSamplers(I, 1, &Data);
                }
                else
                {
                    Device->PSSetSamplers(I, 1, &Data);
                }
            }
        }
    };

    // D3D10 setters do not retain the bound objects. Keep them alive
    // through the draw and ClearState on both backends.
    struct DrawConstants
    {
        DrawCache* Cache = nullptr;
        ComPtr<IUnknown> Buffers[PushSlot + 1];
        ComPtr<IUnknown> VertexPush;
        ComPtr<IUnknown> VertexBase;
        ComPtr<IUnknown> LineViewport;
        ComPtr<IUnknown> Reads[BindingCount][StoragePages];
        ComPtr<IUnknown> StorageSizes;
        ComPtr<IUnknown> Attachments[InputAttachments];
        StageViews Vertex;
        StageViews Pixel;
    };

    struct ImageCopy
    {
        VkImage_T* Image = nullptr;
        VkDeviceMemory_T* Memory = nullptr;
        uint32_t Level = 0;
        uint32_t Offset = 0;
        uint32_t Pitch = 0;
        VkRect2D Region = {};
        uint32_t Slice = 0;
        bool Stencil = false;
        bool Read = false;
        uint8_t* NativeRow = nullptr;

        // D32_SFLOAT_S8_UINT has an eight-byte native footprint, but
        // buffer copies address one tightly packed aspect at a time.
        uint32_t Unit() const
        {
            return this->Stencil ? 1u : this->Image->Stencil() ? 4u :
                this->Image->Bytes();
        }

        void ReadRow(uint8_t* Data, uint8_t const* Pixels) const
        {
            if (this->NativeRow)
            {
                ::memcpy(Data, Pixels, this->Pitch);
                return;
            }
            auto Width = this->Region.extent.width;
            if (!this->Image->Stencil())
            {
                ::memcpy(Data, Pixels, Width * this->Image->Bytes());
                return;
            }
            for (uint32_t X = 0; X < Width; ++X)
            {
                ::memcpy(Data + X * this->Unit(),
                    Pixels + 8 * X + (this->Stencil ? 4 : 0), this->Unit());
            }
        }
    };

    struct TextureCopy
    {
        VkImage_T* Source = nullptr;
        VkImage_T* Target = nullptr;
        VkImageCopy Region = {};
    };

    struct Blit
    {
        VkImage_T* Source = nullptr;
        VkImage_T* Target = nullptr;
        VkImageBlit Region = {};
        VkFilter Filter = VK_FILTER_NEAREST;
        bool Words = false;
        bool Decode = false;
        bool ExtractSample = false;
    };

    VkResult DrawSampleArray(VkImageView_T const& View);
    VkResult RoundTargets(GraphicsState const& State);
    VkResult BlitImage(Blit const& Command);
    VkResult CreateAttachment(
        VkImage_T const& Image,
        uint32_t Level,
        ComPtr<IUnknown>& Target,
        uint32_t Slice = UINT32_MAX);
    DXGI_FORMAT VertexFormat(VkFormat Format);
    uint32_t VertexBytes(VkFormat Format);
    VkResult PrepareStage(
        NativeDevice const& Native,
        GraphicsState const& State,
        StageMap const* Pipeline,
        DrawCache* Cache,
        StageViews& Constants);
    DXGI_FORMAT NativeFormat(VkFormat Format);

    // D3D10.1 and D3D11 expose the same per-target blend equations.
    template<class Target, class Conversion>
    void SetTargetBlend(Target& State, VkPipeline_T const& Pipeline,
        uint32_t Index, Conversion Factor)
    {
        auto const& Blend = Pipeline.Blends[Index];
        auto Separate = Pipeline.SeparateAlpha;
        using Op = decltype(State.BlendOp);
        State.BlendEnable = Blend.blendEnable;
        State.RenderTargetWriteMask = static_cast<UINT8>(Blend.colorWriteMask);
        State.SrcBlend = Factor(Blend.blendEnable ? Blend.srcColorBlendFactor :
            VK_BLEND_FACTOR_ONE, Separate);
        State.DestBlend = Factor(Blend.blendEnable ? Blend.dstColorBlendFactor :
            VK_BLEND_FACTOR_ZERO, Separate);
        State.BlendOp = static_cast<Op>(Blend.blendEnable ?
            Blend.colorBlendOp + 1 : 1);
        State.SrcBlendAlpha = Factor(Blend.blendEnable ?
            Blend.srcAlphaBlendFactor : VK_BLEND_FACTOR_ONE, false);
        State.DestBlendAlpha = Factor(Blend.blendEnable ?
            Blend.dstAlphaBlendFactor : VK_BLEND_FACTOR_ZERO, false);
        State.BlendOpAlpha = static_cast<Op>(Blend.blendEnable ?
            Blend.alphaBlendOp + 1 : 1);
    }

    // Four samples are optional in the underlying API. Probe each typed
    // view at FL10_0, including the SRV used for explicit shader resolves.
    template<typename Device>
    void ProbeSamples(
        Device* Object,
        NativeDevice& Native,
        uint32_t Load,
        uint32_t Sample)
    {
        auto& Caps = Native.Samples;
        Caps.Color = Caps.Depth = Caps.Integer = true;
        for (uint32_t N = 1; N < ARRAYSIZE(Caps.Four); ++N)
        {
            auto Format = static_cast<VkFormat>(N);
            auto Type = NativeFormat(Format);
            if (Type == DXGI_FORMAT_UNKNOWN || SampleOnlyColor(Format))
            {
                continue;
            }
            if (!Native.Bgra && BgraOrder(Format))
            {
                Type = Format == VK_FORMAT_B8G8R8A8_UNORM ?
                    DXGI_FORMAT_R8G8B8A8_UNORM :
                    DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            }
            auto Read = Format == VK_FORMAT_D16_UNORM ? DXGI_FORMAT_R16_UNORM :
                Format == VK_FORMAT_D32_SFLOAT ? DXGI_FORMAT_R32_FLOAT : Type;
            bool Stencil = Format == VK_FORMAT_D32_SFLOAT_S8_UINT;
            if (Stencil)
            {
                // FL10_0 need not expose an MSAA SRV of the packed DSV.
                // Project the aspects through depth and stencil tests into
                // separate R32 multisample targets instead.
                Read = DXGI_FORMAT_R32_FLOAT;
            }
            UINT Levels = 0;
            UINT Flags = 0;
            bool Supported = SUCCEEDED(Object->CheckFormatSupport(Read,
                &Flags));
            if (Format == VK_FORMAT_R32G32_SFLOAT)
            {
                Caps.LinearRG = Supported && (Flags & Sample) != 0;
                Trace("RG32 float filtering=%u flags=0x%X",
                    Caps.LinearRG ? 1u : 0u, Flags);
            }
            Caps.Four[N] = SUCCEEDED(Object->CheckMultisampleQualityLevels(
                Type, 4, &Levels)) && Levels && Supported && (Flags & Load);
            if (Stencil)
            {
                Caps.Stencil = Caps.Four[N] &&
                    Caps.Four[VK_FORMAT_R32_SFLOAT] &&
                    Caps.Four[VK_FORMAT_R32_UINT];
                Caps.Four[N] = Caps.Stencil;
            }
            auto& Common = IsDepthFormat(Format) ? Caps.Depth :
                IntegerStorage(Format) ? Caps.Integer : Caps.Color;
            Common &= Caps.Four[N];
            if (!Caps.Four[N])
            {
                Trace("Four samples unavailable format=%u flags=0x%X levels=%u",
                    N, Flags, Levels);
            }
        }
        Trace("Four samples color=%u depth=%u integer=%u", Caps.Color,
            Caps.Depth, Caps.Integer);
    }

    inline DXGI_FORMAT TexelFormat(VkFormat Format)
    {
        return BgraOrder(Format) ? DXGI_FORMAT_R8G8B8A8_UNORM :
            NativeFormat(Format);
    }
    DXGI_FORMAT TextureFormat(VkImage_T const& Image);
    DXGI_FORMAT ShaderViewFormat(VkImage_T const& Image);
    VkResult ResolveImage(TextureCopy const& Copy);
    VkResult CopyTexture(TextureCopy const& Copy);
    VkResult CopyRegion(TextureCopy const& Copy);
    VkResult TransferPixels(ImageCopy const& Copy);
    VkResult TransferImagePixels(ImageCopy const& Copy);
    VkResult CreateTexture(VkImage_T& Image);
    VkResult CreateVolume(VkImage_T& Image);
    VkResult SampleVolume(VkImageView_T& View);
    VkResult TransferVolume(ImageCopy const& Copy);
    VkResult GetVertexOutput(
        GraphicsState const& State,
        StorageSpan& Output,
        bool Publish);
    VkResult TransferFragmentOutput(
        GraphicsState const& State,
        StorageSpan& Output,
        bool Publish);
    VkResult GetComputeBindings(
        NativeDevice const& Native,
        VkPipeline_T const& Pipeline,
        ComputeState const& State,
        ComputeBindings& Bindings);
    VkResult PublishStorageImages(
        VkPipeline_T const& Pipeline,
        ComputeState const& State);
    VkResult ClearRegion(VkImage_T& Target, uint32_t Level, uint32_t Slice,
        VkRect2D Area, VkImageAspectFlags Aspects, VkClearValue const& Value);
    VkResult SnapshotInput(VkImage_T const& Source, VkImage_T& Target);
    VkResult CreateSampleView(VkImageView_T& View);
    VkResult CopyView(VkImage_T& From, VkImage_T& To, uint32_t Level);
    VkResult RefreshView(VkImageView_T const& View);
    VkResult PrepareSample(VkImageView_T const& View);
    VkResult CreateTexels(
        NativeDevice const& Native,
        VkBufferView_T& View);
    void BindReadOnly(
        NativeDevice const& Native,
        _In_ uint32_t Slot,
        _In_ IUnknown* View);
    VkResult CreateSampler(
        NativeDevice const& Native,
        VkSamplerCreateInfo const& Info,
        VkSampler_T& Sampler);
    VkResult BindResources(
        NativeDevice const& Native,
        Draw const& Command,
        DrawConstants& Constants);
    VkResult CreateConstants(
        NativeDevice const& Native,
        ComPtr<IUnknown>& Target,
        _In_reads_bytes_(Bytes) void const* Data,
        _In_ uint32_t Bytes);
    VkResult SetConstants(
        NativeDevice const& Native,
        DrawConstants& Constants,
        _In_ uint32_t Slot,
        _In_reads_bytes_(Bytes) void const* Data,
        _In_ uint32_t Bytes);
    void SetTexture(
        NativeDevice const& Native,
        _In_ uint32_t Slot,
        VkImageView_T const& Image,
        VkSampler_T const& Sampler);
    void SetGraphicsSampler(
        NativeDevice const& Native,
        _In_ uint32_t Slot,
        VkSampler_T const& Sampler);
    VkResult CopyImage(ImageCopy const& Copy);
    VkResult Present(
        VkImage_T const& Image,
        _In_ IDXGISwapChain* Chain);
    void Clear(
        VkFramebuffer_T::Attachment const& Target,
        VkClearValue const& Value,
        VkImageAspectFlags Aspects);

    struct GeneratedStages
    {
        ComPtr<ID3DBlob> Stores;
        ComPtr<ID3DBlob> Coverage;
        ComPtr<ID3DBlob> Lines;
        bool PrimitiveId = false;
        bool FragmentPosition = false;
    };

    VkResult TranslateGraphics(
        NativeDevice const& Native,
        VkPipelineShaderStageCreateInfo const& Stage,
        VkPipelineLayout_T const& Layout,
        VkPipeline_T& Pipeline,
        VkPipelineCache Cache,
        uint64_t& FragmentInputs,
        ComPtr<ID3DBlob>& Code,
        GeneratedStages& Stages);
    VkResult CompileCached(
        NativeDevice const& Native,
        VkPipelineCache Cache,
        bool CachedOnly,
        VkShaderStageFlagBits Stage,
        char const* Source,
        size_t Length,
        ComPtr<ID3DBlob>& Code);
    VkResult CompileGraphicsShader(
        NativeDevice const& Native,
        VkShaderStageFlagBits Stage,
        _In_reads_bytes_(Length) char const* Source,
        _In_ size_t Length,
        ComPtr<ID3DBlob>& Code);
    VkResult CreateGraphicsState(
        NativeDevice const& Native,
        VkGraphicsPipelineCreateInfo const& Info,
        _In_ ID3DBlob* Vertex,
        _In_opt_ ID3DBlob* Pixel,
        VkPipeline_T& Pipeline,
        GeneratedStages const& Stages = {});
    VkResult ExecuteDraw(
        NativeDevice const& Native,
        Draw const& Command);
}
