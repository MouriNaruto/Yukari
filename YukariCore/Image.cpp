/*
 * PROJECT:    Yukari
 * FILE:       Image.cpp
 * PURPOSE:    2D image allocation, linear layouts and identity views
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include "PackedColor.h"
#include "Etc.h"
#include <algorithm>
#include <cstdio>
#include <cstring>

DXGI_FORMAT Yukari::NativeFormat(VkFormat Format)
{
    switch (Components(Format))
    {
    case VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
    case VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK:
    case VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
    case VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK:
    case VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
    case VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_EAC_R11_UNORM_BLOCK:
        return DXGI_FORMAT_R16_UNORM;
    case VK_FORMAT_EAC_R11_SNORM_BLOCK:
        return DXGI_FORMAT_R16_SNORM;
    case VK_FORMAT_EAC_R11G11_UNORM_BLOCK:
        return DXGI_FORMAT_R16G16_UNORM;
    case VK_FORMAT_EAC_R11G11_SNORM_BLOCK:
        return DXGI_FORMAT_R16G16_SNORM;
    case VK_FORMAT_B4G4R4A4_UNORM_PACK16:
    case VK_FORMAT_R5G6B5_UNORM_PACK16:
    case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
    case VK_FORMAT_R16G16B16A16_UNORM:
        return DXGI_FORMAT_R16G16B16A16_UNORM;
    case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
        return DXGI_FORMAT_R9G9B9E5_SHAREDEXP;
    case VK_FORMAT_R8_UNORM:
        return DXGI_FORMAT_R8_UNORM;
    case VK_FORMAT_R8_SNORM:
        return DXGI_FORMAT_R8_SNORM;
    case VK_FORMAT_R8_UINT:
        return DXGI_FORMAT_R8_UINT;
    case VK_FORMAT_R8_SINT:
        return DXGI_FORMAT_R8_SINT;
    case VK_FORMAT_R8G8_UNORM:
        return DXGI_FORMAT_R8G8_UNORM;
    case VK_FORMAT_R8G8_SNORM:
        return DXGI_FORMAT_R8G8_SNORM;
    case VK_FORMAT_R8G8_UINT:
        return DXGI_FORMAT_R8G8_UINT;
    case VK_FORMAT_R8G8_SINT:
        return DXGI_FORMAT_R8G8_SINT;
    case VK_FORMAT_R16_UINT:
        return DXGI_FORMAT_R16_UINT;
    case VK_FORMAT_R16_SINT:
        return DXGI_FORMAT_R16_SINT;
    case VK_FORMAT_R16_SFLOAT:
        return DXGI_FORMAT_R16_FLOAT;
    case VK_FORMAT_R16G16_UINT:
        return DXGI_FORMAT_R16G16_UINT;
    case VK_FORMAT_R16G16_SINT:
        return DXGI_FORMAT_R16G16_SINT;
    case VK_FORMAT_R16G16_SFLOAT:
        return DXGI_FORMAT_R16G16_FLOAT;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
        return DXGI_FORMAT_R11G11B10_FLOAT;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case VK_FORMAT_A2B10G10R10_UINT_PACK32:
        return DXGI_FORMAT_R10G10B10A2_UINT;
    case VK_FORMAT_B8G8R8A8_SRGB:
        return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    case VK_FORMAT_R8G8B8A8_SNORM:
        return DXGI_FORMAT_R8G8B8A8_SNORM;
    case VK_FORMAT_R8G8B8A8_UNORM:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_R8G8B8A8_UINT:
        return DXGI_FORMAT_R8G8B8A8_UINT;
    case VK_FORMAT_R8G8B8A8_SINT:
        return DXGI_FORMAT_R8G8B8A8_SINT;
    case VK_FORMAT_R16G16B16A16_UINT:
        return DXGI_FORMAT_R16G16B16A16_UINT;
    case VK_FORMAT_R16G16B16A16_SINT:
        return DXGI_FORMAT_R16G16B16A16_SINT;
    case VK_FORMAT_B8G8R8A8_UNORM:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_R32_UINT:
        return DXGI_FORMAT_R32_UINT;
    case VK_FORMAT_R32_SINT:
        return DXGI_FORMAT_R32_SINT;
    case VK_FORMAT_R32_SFLOAT:
        return DXGI_FORMAT_R32_FLOAT;
    case VK_FORMAT_R32G32_SINT:
        return DXGI_FORMAT_R32G32_SINT;
    case VK_FORMAT_R32G32_UINT:
        return DXGI_FORMAT_R32G32_UINT;
    case VK_FORMAT_R32G32_SFLOAT:
        return DXGI_FORMAT_R32G32_FLOAT;
    case VK_FORMAT_R32G32B32A32_SINT:
        return DXGI_FORMAT_R32G32B32A32_SINT;
    case VK_FORMAT_R32G32B32A32_UINT:
        return DXGI_FORMAT_R32G32B32A32_UINT;
    case VK_FORMAT_R32G32B32A32_SFLOAT:
        return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case VK_FORMAT_R8G8B8A8_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case VK_FORMAT_D16_UNORM:
        return DXGI_FORMAT_D16_UNORM;
    case VK_FORMAT_D32_SFLOAT:
        return DXGI_FORMAT_D32_FLOAT;
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
        return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

DXGI_FORMAT Yukari::TextureFormat(VkImage_T const& Image)
{
    if (Image.Stencil())
    {
        return DXGI_FORMAT_R32G8X24_TYPELESS;
    }
    // A depth resource may need both a DSV and a typed sampling view.
    if (Image.Depth())
    {
        return Image.Format == VK_FORMAT_D16_UNORM ?
            DXGI_FORMAT_R16_TYPELESS : DXGI_FORMAT_R32_TYPELESS;
    }
    if (BgraOrder(Image.Format) &&
        (Image.Volume || !Image.Device->PhysicalDevice->Bgra))
    {
        return Image.Format == VK_FORMAT_B8G8R8A8_UNORM ?
            DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    }
    return NativeFormat(Image.Format);
}

DXGI_FORMAT Yukari::ShaderViewFormat(VkImage_T const& Image)
{
    if (Image.EtcSrgb())
    {
        return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    }
    if (Image.Stencil())
    {
        return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    }
    if (Image.Depth())
    {
        return Image.Format == VK_FORMAT_D16_UNORM ?
            DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R32_FLOAT;
    }
    return TextureFormat(Image);
}

namespace
{
    // Share the full-screen triangle between blits, depth transfer writes
    // and the channel exchange at non-native BGRA transfer boundaries.
    VkResult DrawTexture(
        VkImage_T& Source,
        VkImage_T& Target,
        Yukari::Blit const* Blit,
        VkClearValue const* Clear = nullptr,
        uint32_t Level = 0,
        uint32_t Plane = 0,
        VkRect2D Area = {},
        VkImageAspectFlags Aspects = 0,
        bool Exponent = false)
    {
        constexpr char Vertex[] =
            "float4 main(uint id : SV_VertexID) : SV_Position {"
            " return float4(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0,"
            " 0.0, 1.0); }";
        constexpr char Swap[] =
            "Texture2D<float4> tex : register(t0);"
            "float4 main(float4 p : SV_Position) : SV_Target {"
            " return tex.Load(int3(int2(p.xy), 0)).bgra; }";
        constexpr char Color[] =
            "Texture%uD<%s> tex : register(t0);"
            "SamplerState state : register(s0);"
            "cbuffer Map : register(b13) { float4 origin; float4 scale; };"
            "%s main(float4 p : SV_Position) : SV_Target {"
            " float2 uv = origin.xy + (p.xy - origin.zw) * scale.xy;"
            " return %s; }";
        constexpr char Resolve[] =
            "Texture2DMS<%s, 4> tex : register(t0);"
            "cbuffer Map : register(b13) { float4 origin; float4 scale; };"
            "%s main(float4 p : SV_Position) : SV_Target {"
            " int2 q = int2(origin.xy + p.xy - origin.zw);"
            " return %s; }";
        constexpr char Depth[] =
            "Texture2D<float> tex : register(t0);"
            "SamplerState state : register(s0);"
            "cbuffer Map : register(b13) { float4 origin; float4 scale; };"
            "float main(float4 p : SV_Position) : SV_Depth {"
            " float2 uv = origin.xy + (p.xy - origin.zw) * scale.xy;"
            " return tex.SampleLevel(state, uv, 0); }";
        constexpr char Stencil[] =
            "Texture2D<uint> tex : register(t0);"
            "cbuffer Map : register(b13) { float4 origin; float4 scale; };"
            "void main(float4 p : SV_Position) {"
            " int2 q = int2(origin.xy + p.xy - origin.zw);"
            " uint bit = uint(scale.w);"
            " if (bit != 0u && (tex.Load(int3(q,0)) & bit) == 0u) discard; }";
        // Address both planes at the same texel, including reversed edges.
        constexpr char DepthPlane[] =
            "Texture2D<float> tex : register(t0);"
            "cbuffer Map : register(b13) { float4 origin; float4 scale; };"
            "float main(float4 p : SV_Position) : SV_Depth {"
            " int2 q = int2(origin.xy + (p.xy - origin.zw) * scale.xy);"
            " return tex.Load(int3(q,0)); }";
        constexpr char StencilPlane[] =
            "Texture2D<uint2> tex : register(t0);"
            "cbuffer Map : register(b13) { float4 origin; float4 scale; };"
            "void main(float4 p : SV_Position) {"
            " int2 q = int2(origin.xy + (p.xy - origin.zw) * scale.xy);"
            " uint bit = uint(scale.w);"
            " if (bit && (tex.Load(int3(q,0)).y & bit) == 0u) discard; }";
        constexpr char ResolveDepth[] =
            "Texture2DMS<float,4> tex : register(t0);"
            "float main(float4 p : SV_Position) : SV_Depth {"
            " return tex.Load(int2(p.xy), 0); }";
        constexpr char ResolveStencil[] =
            "Texture2DMS<uint,4> tex : register(t0);"
            "cbuffer Map : register(b13) { float4 origin; float4 scale; };"
            "void main(float4 p : SV_Position) {"
            " uint bit = uint(scale.w);"
            " if (bit && (tex.Load(int2(p.xy), 0) & bit) == 0u) discard; }";
        constexpr char Extract[] =
            "Texture2D<uint2> tex : register(t0);"
            "uint main(float4 p : SV_Position) : SV_Target {"
            " return tex.Load(int3(int2(p.xy), 0)).y; }";
        constexpr char ExtractSamples[] =
            "cbuffer Test : register(b13) { uint value; };"
            "uint main() : SV_Target { return value; }";
        constexpr char TestDepth[] =
            "Texture2DMS<float,4> prior : register(t0);"
            "cbuffer Test : register(b13) { uint bit; uint lane; };"
            "float main(float4 p : SV_Position, out float d : SV_Depth)"
            " : SV_Target {"
            " int2 q = int2(p.xy);"
            " float x = lane == 0u ? prior.Load(q,0) :"
            " lane == 1u ? prior.Load(q,1) :"
            " lane == 2u ? prior.Load(q,2) : prior.Load(q,3);"
            " uint v = asuint(x) | bit;"
            " if (v > 0x3f800000u) discard;"
            " d = asfloat(v); return d; }";
        constexpr char FloatClear[] =
            "cbuffer Bits : register(b13) { float4 Value; };"
            "float4 main() : SV_Target { return Value; }";
        constexpr char DepthClear[] =
            "cbuffer Bits : register(b13) { float Value; };"
            "float main() : SV_Depth { return Value; }";
        constexpr char UnsignedClear[] =
            "cbuffer Bits : register(b13) { uint4 Value; };"
            "uint4 main() : SV_Target { return Value; }";
        constexpr char SignedClear[] =
            "cbuffer Bits : register(b13) { int4 Value; };"
            "int4 main() : SV_Target { return Value; }";
        bool Signed = Yukari::SignedStorage(Target.Format);
        bool Integer = Yukari::IntegerStorage(Target.Format);
        auto Device = Source.Device;
        auto const& Native = Device->Native;
        auto& Vs = Device->TransferVertex;
        bool Multisample = Source.Samples == VK_SAMPLE_COUNT_4_BIT;
        auto Kind = Signed ? 2 : Integer ? 1 : 0;
        bool Aspect = Blit && Source.Depth() && !Target.Depth() &&
            (Source.Stencil() || Multisample);
        bool ReadStencil = Aspect && Integer;
        bool ReadDepth = Aspect && !Integer;
        bool Clone = !Aspect && Multisample && Blit &&
            (Target.Samples == VK_SAMPLE_COUNT_4_BIT || Blit->ExtractSample);
        bool Planes = Blit && Target.Stencil() && Source.Stencil();
        bool ResolvePlane = Blit && Multisample && Target.Depth();
        bool Write = Blit && Target.Stencil() &&
            ((!Source.Depth() && !ResolvePlane) ||
                Aspects == VK_IMAGE_ASPECT_STENCIL_BIT);
        bool Words = Blit && Blit->Words;
        auto Layout = Yukari::Packed16(Words && Integer ? Source.Format :
            Target.Format);
        using PassType = Yukari::ColorPass;
        auto Operation = Clear ? PassType::Clear : Words && !Integer ?
            PassType::Expand : Words ? (Source.Volume ? PassType::VolumePack :
                PassType::Pack) : Clone ? PassType::Sample : Multisample ?
            PassType::Resolve : Source.Volume ? PassType::VolumeFilter :
            PassType::Filter;
        auto Index = static_cast<uint32_t>(Operation);
        bool Decode = Blit && Blit->Decode;
        auto& Ps = Decode ? Device->DecodeEtc[Yukari::EtcKind(Target.Format)] :
            Layout ? Device->PackedColors[Layout - 1][Index] :
            Exponent ? Device->ExponentClear :
            Clear ? Device->TransferClear[Target.Depth() ? 3 : Kind] :
            ReadDepth ? Device->DepthSamples :
            ReadStencil ? Device->StencilRead[Multisample] :
            ResolvePlane ? Device->DepthStencilResolve[Write] :
            Planes ? Device->DepthStencilBlit[Write] :
            Write ? Device->StencilWrite :
            Clone ? Device->TransferSamples[Kind] :
            Multisample ? Device->TransferResolve[Kind] :
            !Blit ? Device->TransferSwizzle : Target.Depth() ?
            Device->TransferDepth : Device->TransferColor[Source.Volume][Kind];
        VkResult Result = VK_SUCCESS;
        if (!Vs)
        {
            Result = Yukari::CompileGraphicsShader(Native,
                VK_SHADER_STAGE_VERTEX_BIT, Vertex, sizeof(Vertex) - 1, Vs);
        }
        if (Result == VK_SUCCESS && !Ps && Decode)
        {
            Result = Yukari::CompileEtc(Native, Yukari::EtcKind(Target.Format),
                Ps);
        }
        else if (Result == VK_SUCCESS && !Ps && Layout)
        {
            Result = Yukari::CompileColorPass(Native, Layout, Operation, Ps);
        }
        else if (Result == VK_SUCCESS && !Ps)
        {
            char Shader[512];
            auto Pixel = Exponent ? Yukari::SharedClear :
                Clear ? (Target.Depth() ? DepthClear : Signed ?
                SignedClear : Integer ? UnsignedClear : FloatClear) :
                Blit ? Depth : Swap;
            auto Type = Signed ? "int4" : Integer ? "uint4" : "float4";
            if (ReadDepth)
            {
                Pixel = TestDepth;
            }
            else if (ReadStencil)
            {
                Pixel = Multisample ? ExtractSamples : Extract;
            }
            else if (ResolvePlane)
            {
                Pixel = Write ? ResolveStencil : ResolveDepth;
            }
            else if (Planes)
            {
                Pixel = Write ? StencilPlane : DepthPlane;
            }
            else if (Write)
            {
                Pixel = Stencil;
            }
            else if (Blit && Multisample)
            {
                // Integer resolves select one sample. Average color samples
                // in linear space, before the target format's conversion.
                auto Read = Clone ?
                    "scale.w == 0 ? tex.Load(q, 0) : "
                    "scale.w == 1 ? tex.Load(q, 1) : "
                    "scale.w == 2 ? tex.Load(q, 2) : tex.Load(q, 3)" :
                    Integer ? "tex.Load(q, 0)" :
                    "0.25f * (tex.Load(q, 0) + tex.Load(q, 1) + "
                    "tex.Load(q, 2) + tex.Load(q, 3))";
                if (::sprintf_s(Shader, Resolve, Type, Type, Read) < 0)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Pixel = Shader;
            }
            else if (Blit && !Target.Depth())
            {
                auto Read = Integer ? (Source.Volume ?
                    "tex.Load(int4(int2(uv), int(scale.z), 0))" :
                    "tex.Load(int3(int2(uv), 0))") : Source.Volume ?
                    "tex.SampleLevel(state, float3(uv, scale.z), 0)" :
                    "tex.SampleLevel(state, uv, 0)";
                if (::sprintf_s(Shader, Color, Source.Volume ? 3u : 2u,
                    Type, Type, Read) < 0)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Pixel = Shader;
            }
            Result = Yukari::CompileGraphicsShader(Native,
                VK_SHADER_STAGE_FRAGMENT_BIT, Pixel, ::strlen(Pixel), Ps);
        }
        if (Result != VK_SUCCESS)
        {
            // Reflection can reject an otherwise successfully built blob.
            Vs.Reset();
            Ps.Reset();
            return Result;
        }
        VkPipeline_T Pipeline;
        Pipeline.RasterSamples = Target.Samples;
        if (Clone && !Blit->ExtractSample)
        {
            Pipeline.SampleMask = 1u << Plane;
        }
        VkPipelineVertexInputStateCreateInfo Input = {};
        VkPipelineRasterizationStateCreateInfo Raster = {};
        VkGraphicsPipelineCreateInfo Info = {};
        Info.pVertexInputState = &Input;
        Info.pRasterizationState = &Raster;
        VkPipelineDepthStencilStateCreateInfo DepthState = {};
        if (Write || (Clear && (Aspects & VK_IMAGE_ASPECT_STENCIL_BIT)))
        {
            DepthState.stencilTestEnable = VK_TRUE;
            DepthState.front.compareOp = VK_COMPARE_OP_ALWAYS;
            DepthState.front.passOp = VK_STENCIL_OP_REPLACE;
            DepthState.front.writeMask = Write && Plane ? Plane : 255u;
            DepthState.back = DepthState.front;
            if (Aspects & VK_IMAGE_ASPECT_DEPTH_BIT)
            {
                DepthState.depthTestEnable = VK_TRUE;
                DepthState.depthWriteEnable = VK_TRUE;
                DepthState.depthCompareOp = VK_COMPARE_OP_ALWAYS;
            }
            Info.pDepthStencilState = &DepthState;
        }
        else if (Aspect && Multisample)
        {
            // A read-only DSV test determines coverage separately for
            // each sample. Neither operation changes depth or stencil.
            DepthState.depthTestEnable = ReadDepth;
            DepthState.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
            DepthState.stencilTestEnable = ReadStencil;
            DepthState.front.compareOp = VK_COMPARE_OP_EQUAL;
            DepthState.front.compareMask = 255;
            DepthState.back = DepthState.front;
            Info.pDepthStencilState = &DepthState;
        }
        else if (Target.Depth())
        {
            DepthState.depthTestEnable = VK_TRUE;
            DepthState.depthWriteEnable = VK_TRUE;
            DepthState.depthCompareOp = VK_COMPARE_OP_ALWAYS;
            Info.pDepthStencilState = &DepthState;
        }
        Result = Yukari::CreateGraphicsState(Native, Info, Vs.Get(), Ps.Get(),
            Pipeline);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        VkImageView_T View;
        View.Image = &Source;
        View.RawStencil = ReadStencil || (Planes && Write);
        View.Base = Blit ? Blit->Region.srcSubresource.mipLevel : 0;
        View.Count = 1;
        if (!Clear && !(Aspect && Multisample))
        {
            Result = Source.Volume ? Yukari::SampleVolume(View) :
                Yukari::CreateSampleView(View);
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
        }
        VkRenderPass_T::Phase Pass;
        auto& Attachment = Target.Depth() ? Pass.Depth : Pass.Color;
        Attachment.attachment = 0;
        VkFramebuffer_T Frame;
        if (Blit)
        {
            Level = Blit->Region.dstSubresource.mipLevel;
        }
        Result = Frame.Targets[0].Select(&Target, Level);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        Frame.Size = Target.Extent(Level);
        Yukari::Draw Draw;
        Draw.State.Pass = &Pass;
        Draw.State.Frame = &Frame;
        Draw.State.Pipeline = &Pipeline;
        Draw.State.Reference[0] = Clear && Target.Stencil() ?
            Clear->depthStencil.stencil : Write && Plane ? 255u : 0;
        Draw.State.Viewport = { 0, 0, static_cast<float>(Frame.Size.width),
            static_cast<float>(Frame.Size.height), 0, 1 };
        Draw.State.Scissor.extent = Frame.Size;
        Draw.Count = 3;
        Draw.Instances = 1;
        VkSampler_T Sampler;
        if (Aspect && Multisample)
        {
            Pass.Depth.attachment = 1;
            Result = Frame.Targets[1].Select(&Source, Level);
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
            Draw.Blit = true;
            if (ReadStencil)
            {
                // Exactly one reference matches each sample. The fixed
                // stencil comparison gates the R32_UINT write on the GPU.
                for (uint32_t I = 0; I < 256; ++I)
                {
                    Draw.State.Reference[0] = I;
                    ::memcpy(Draw.State.FragmentPush, &I, sizeof(I));
                    Result = Yukari::ExecuteDraw(Native, Draw);
                    if (Result != VK_SUCCESS)
                    {
                        return Result;
                    }
                }
                return VK_SUCCESS;
            }
            // Positive FP32 depth in [0,1] has monotonic unsigned bits.
            // Refine each sample's lower bound, retaining a candidate only
            // where its SV_Depth passed the hardware test against the DSV.
            VkImage_T Prior;
            Prior.Device = Device;
            Prior.Size = Frame.Size;
            Prior.Format = VK_FORMAT_R32_SFLOAT;
            Prior.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
            Prior.Samples = Source.Samples;
            Result = Yukari::CreateTexture(Prior);
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
            VkImageView_T Snapshot;
            Snapshot.Image = &Prior;
            Snapshot.Count = 1;
            Result = Yukari::CreateSampleView(Snapshot);
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
            Yukari::Clear(Frame.Targets[0], {}, VK_IMAGE_ASPECT_COLOR_BIT);
            Yukari::TextureCopy Copy;
            Copy.Source = &Target;
            Copy.Target = &Prior;
            Copy.Region.srcSubresource.mipLevel = Level;
            Copy.Region.extent = { Frame.Size.width, Frame.Size.height, 1 };
            for (uint32_t Bit = 1u << 29; Bit; Bit >>= 1)
            {
                Result = Yukari::ResolveImage(Copy);
                if (Result != VK_SUCCESS)
                {
                    return Result;
                }
                for (uint32_t Lane = 0; Lane < 4; ++Lane)
                {
                    Pipeline.SampleMask = 1u << Lane;
                    uint32_t Values[] = { Bit, Lane };
                    ::memcpy(Draw.State.FragmentPush, Values, sizeof(Values));
                    Yukari::BindReadOnly(Native, 0, Snapshot.Sample.Get());
                    Result = Yukari::ExecuteDraw(Native, Draw);
                    if (Result != VK_SUCCESS)
                    {
                        return Result;
                    }
                }
            }
            return VK_SUCCESS;
        }
        uint32_t First = 0;
        uint32_t End = Target.Planes(Level);
        float Mapping[8] = {};
        Mapping[7] = static_cast<float>(Plane);
        float Origin = 0;
        float Step = 0;
        if (Clear)
        {
            Draw.State.Scissor = Area;
            if (Plane != UINT32_MAX)
            {
                First = Plane;
                End = Plane + 1;
            }
            ::memcpy(Draw.State.FragmentPush, Clear, sizeof(*Clear));
            if (Integer)
            {
                Yukari::Trace("Integer clear format=%u level=%u bits=%08X",
                    Target.Format, Level, Clear->color.uint32[0]);
            }
        }
        else if (Blit)
        {
            // SV_Position is the absolute pixel center. Use signed spans
            // for both endpoints so either rectangle may be reversed.
            auto A = Blit->Region.srcOffsets;
            auto B = Blit->Region.dstOffsets;
            auto Size = Source.Extent(View.Base);
            // Integer blits use texel coordinates and a typed Load, never
            // a filtered or floating-point conversion of the texel values.
            bool Texels = Integer || Multisample || Write || Words || Planes;
            float X = Texels ? 1.0f : static_cast<float>(Size.width);
            float Y = Texels ? 1.0f : static_cast<float>(Size.height);
            float Z = Integer || Words ? 1.0f :
                static_cast<float>(Source.Planes(View.Base));
            auto Start = [](int32_t Low, int32_t High, uint32_t Span)
            {
                // A zero-size source dimension samples a constant slice.
                // Clamp the far endpoint for integer Load as well.
                return Low == High && static_cast<uint32_t>(Low) == Span ?
                    Low - 1 : Low;
            };
            Mapping[0] = Start(A[0].x, A[1].x, Size.width) / X;
            Mapping[1] = Start(A[0].y, A[1].y, Size.height) / Y;
            Mapping[2] = static_cast<float>(B[0].x);
            Mapping[3] = static_cast<float>(B[0].y);
            Mapping[4] = (A[1].x - A[0].x) / X / (B[1].x - B[0].x);
            Mapping[5] = (A[1].y - A[0].y) / Y / (B[1].y - B[0].y);
            First = std::min(B[0].z, B[1].z);
            End = std::max(B[0].z, B[1].z);
            Step = (A[1].z - A[0].z) / Z / (B[1].z - B[0].z);
            Origin = Start(A[0].z, A[1].z, Source.Planes(View.Base)) / Z +
                (0.5f - B[0].z) * Step;
            Draw.Blit = true;
            auto& Clip = Draw.State.Scissor;
            Clip.offset.x = std::min(B[0].x, B[1].x);
            Clip.offset.y = std::min(B[0].y, B[1].y);
            Clip.extent.width = std::max(B[0].x, B[1].x) - Clip.offset.x;
            Clip.extent.height = std::max(B[0].y, B[1].y) - Clip.offset.y;
            VkSamplerCreateInfo Sample = {};
            Sample.magFilter = Blit->Filter;
            Sample.minFilter = Blit->Filter;
            Sample.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            Sample.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            Sample.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            Result = Yukari::CreateSampler(Native, Sample, Sampler);
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
        }
        else
        {
            Yukari::Trace("BGRA transfer swizzle");
        }
        // The pixel shader addresses the first slice of its RTV. Restrict
        // the view and rebind the source for each successive destination.
        for (uint32_t N = First; N < End; ++N)
        {
            if (N)
            {
                Result = Yukari::CreateAttachment(Target, Level,
                    Frame.Targets[0].View, N);
                if (Result != VK_SUCCESS)
                {
                    return Result;
                }
            }
            if (Blit)
            {
                Mapping[6] = Origin + N * Step;
                ::memcpy(Draw.State.FragmentPush, Mapping, sizeof(Mapping));
                auto Size = Draw.State.Scissor.extent;
                Yukari::Trace("Blit from=%u to=%u filter=%u size=%ux%u",
                    Source.Format, Target.Format, Blit->Filter,
                    Size.width, Size.height);
            }
            if (!Clear)
            {
                Yukari::SetTexture(Native, 0, View, Sampler);
            }
            Result = Yukari::ExecuteDraw(Native, Draw);
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
        }
        return VK_SUCCESS;
    }
}

namespace
{
    // Encode the clear on the GPU, then transfer the bits unchanged.
    // A shared-exponent texture is sampleable but has no RTV on FL10_0.
    VkResult ClearExponent(VkImage_T& Image, uint32_t Level,
        VkClearValue const& Value)
    {
        VkImage_T Bits;
        Bits.Device = Image.Device;
        Bits.Format = VK_FORMAT_R32_UINT;
        Bits.Size = Image.Extent(Level);
        auto Result = Yukari::CreateTexture(Bits);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        Result = DrawTexture(Bits, Bits, nullptr, &Value, 0, UINT32_MAX,
            { {}, Bits.Size }, VK_IMAGE_ASPECT_COLOR_BIT, true);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        Yukari::ImageCopy Copy;
        Copy.Image = &Bits;
        Copy.Memory = Image.Memory;
        Copy.Offset = Image.MipOffset(Level);
        Copy.Read = true;
        Copy.Pitch = Bits.Size.width * 4;
        Copy.Region.extent = Bits.Size;
        Result = Yukari::TransferPixels(Copy);
        Copy.Image = &Image;
        Copy.Read = false;
        Copy.Level = Level;
        for (; Result == VK_SUCCESS && Copy.Slice < Image.Planes(Level);
            ++Copy.Slice)
        {
            Result = Image.Volume ? Yukari::TransferVolume(Copy) :
                Yukari::TransferPixels(Copy);
        }
        return Result;
    }
}

// Native clears ignore the scissor and convert integers through FP32.
// Use a typed pixel output for rectangles and exact integer clears.
VkResult Yukari::ClearRegion(VkImage_T& Target, uint32_t Level, uint32_t Slice,
    VkRect2D Area, VkImageAspectFlags Aspects, VkClearValue const& Value)
{
    if (Target.SharedExponent())
    {
        return ::ClearExponent(Target, Level, Value);
    }
    auto Size = Target.Extent(Level);
    bool Draw = IntegerStorage(Target.Format) || Target.Volume ||
        Packed16(Target.Format) ||
        Area.extent.width != Size.width || Area.extent.height != Size.height;
    Trace("Clear format=%u mip=%u slice=%u aspect=%u rect=%d,%d,%ux%u draw=%u",
        Target.Format, Level, Slice, Aspects, Area.offset.x, Area.offset.y,
        Area.extent.width, Area.extent.height, Draw ? 1u : 0u);
    if (Draw)
    {
        return ::DrawTexture(Target, Target, nullptr, &Value, Level, Slice,
            Area, Aspects);
    }
    VkFramebuffer_T::Attachment View;
    auto Result = View.Select(&Target, Level, Slice);
    if (Result == VK_SUCCESS)
    {
        Clear(View, Value, Aspects);
    }
    return Result;
}

// FL10_0 cannot copy MS subresources into an array. Use the same typed
// per-sample pixel loads as a color copy. For stages without ld_ms, expose
// each sample as a separate single-sample slice in layer-major order.
VkResult Yukari::DrawSampleArray(VkImageView_T const& View)
{
    auto Image = View.Image;
    if (Image->Depth() || Image->Samples != VK_SAMPLE_COUNT_4_BIT ||
        View.Base || View.Count != 1 || !View.Array)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    VkImage_T Target;
    Target.Device = Image->Device;
    Target.Format = Image->Format;
    Target.Size = Image->Size;
    Target.Texture = View.Array;
    Target.Samples = View.SamplePlanes ? VK_SAMPLE_COUNT_1_BIT : Image->Samples;
    Blit Operation;
    Operation.Target = &Target;
    Operation.ExtractSample = View.SamplePlanes;
    Operation.Region.srcOffsets[1] = { static_cast<int32_t>(Target.Size.width),
        static_cast<int32_t>(Target.Size.height), 1 };
    Operation.Region.dstOffsets[1] = Operation.Region.srcOffsets[1];
    for (uint32_t N = 0; N < View.Layers; ++N)
    {
        Operation.Source = Image->Layer(N);
        for (uint32_t Lane = 0; Lane < 4; ++Lane)
        {
            if (!Lane || View.SamplePlanes)
            {
                auto Slice = View.SamplePlanes ? N * 4 + Lane : N;
                auto Status = CreateAttachment(Target, 0, Target.Target, Slice);
                if (Status != VK_SUCCESS)
                {
                    return Status;
                }
            }
            auto Status = ::DrawTexture(*Operation.Source, Target, &Operation,
                nullptr, 0, Lane);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
        }
    }
    Trace("SM4 sample array first=%u layers=%u samples=4 planes=%u",
        View.FirstLayer, View.Layers, View.SamplePlanes ? 1u : 0u);
    return Complete(Image->Device->Native);
}

VkResult Yukari::ResolveImage(TextureCopy const& Copy)
{
    Blit Operation;
    Operation.Source = Copy.Source;
    Operation.Target = Copy.Target;
    Operation.Filter = VK_FILTER_NEAREST;
    auto const& Region = Copy.Region;
    Operation.Region.srcSubresource = Region.srcSubresource;
    Operation.Region.dstSubresource = Region.dstSubresource;
    auto Set = [&](VkOffset3D* Box, VkOffset3D Origin)
    {
        Box[0] = Origin;
        Box[1] = { Origin.x + static_cast<int32_t>(Region.extent.width),
            Origin.y + static_cast<int32_t>(Region.extent.height),
            Origin.z + 1 };
    };
    Set(Operation.Region.srcOffsets, Region.srcOffset);
    Set(Operation.Region.dstOffsets, Region.dstOffset);
    if (Copy.Target->Samples == VK_SAMPLE_COUNT_4_BIT)
    {
        // At FL10_0 CopyResource is not a portable way to publish an
        // MSAA texture. Copy each sample with a typed Load and OM mask.
        if (Copy.Source->Depth() || Copy.Target->Depth())
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        for (uint32_t Lane = 0; Lane < 4; ++Lane)
        {
            auto Status = ::DrawTexture(*Copy.Source, *Copy.Target,
                &Operation, nullptr, 0, Lane);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
        }
        Trace("Sample copy count=4 format=%u", Copy.Source->Format);
        return Complete(Copy.Source->Device->Native);
    }
    if (Copy.Source->Depth())
    {
        // An SM4 multisampled DSV need not have an SRV. Project each
        // requested plane through the hardware tests, then read sample
        // zero only. The scissor and write masks preserve all other data.
        auto Aspects = Region.srcSubresource.aspectMask;
        for (auto Aspect : { VK_IMAGE_ASPECT_DEPTH_BIT,
            VK_IMAGE_ASPECT_STENCIL_BIT })
        {
            if (!(Aspects & Aspect))
            {
                continue;
            }
            bool Stencil = Aspect == VK_IMAGE_ASPECT_STENCIL_BIT;
            VkImage_T Samples;
            Samples.Device = Copy.Source->Device;
            Samples.Size = Copy.Source->Size;
            Samples.Format = Stencil ? VK_FORMAT_R32_UINT :
                VK_FORMAT_R32_SFLOAT;
            Samples.Samples = Copy.Source->Samples;
            Samples.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
            auto Status = CreateTexture(Samples);
            if (Status == VK_SUCCESS)
            {
                Status = CopyView(*Copy.Source, Samples, 0);
            }
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
            Operation.Source = &Samples;
            if (Stencil)
            {
                Operation.Region.srcSubresource.aspectMask = Aspect;
                Status = BlitImage(Operation);
            }
            else
            {
                Status = ::DrawTexture(Samples, *Copy.Target, &Operation);
                if (Status == VK_SUCCESS)
                {
                    Status = Complete(Samples.Device->Native);
                }
            }
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
            Trace("Depth stencil sample=0 aspect=%u size=%ux%u",
                Aspect, Region.extent.width, Region.extent.height);
        }
        return VK_SUCCESS;
    }
    auto Result = BlitImage(Operation);
    if (Result == VK_SUCCESS)
    {
        Trace("Resolve samples=%u format=%u size=%ux%u", Copy.Source->Samples,
            Copy.Source->Format, Region.extent.width, Region.extent.height);
    }
    return Result;
}

VkResult Yukari::BlitImage(Blit const& Command)
{
    auto Source = Command.Source;
    auto Operation = Command;
    uint32_t From = Command.Region.srcSubresource.mipLevel;
    VkImage_T Snapshot;
    if (Source == Command.Target)
    {
        // D3D must not bind overlapping input and output subresources.
        Snapshot.Device = Source->Device;
        Snapshot.Format = Source->Format;
        Snapshot.Size = Source->Extent(From);
        Snapshot.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        Snapshot.Volume = Source->Volume;
        Snapshot.Slices = Source->Planes(From);
        VkResult Result = Source->Volume ? CreateVolume(Snapshot) :
            CreateTexture(Snapshot);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        if (Source->Stencil())
        {
            // FL10_0 cannot copy directly into a depth/stencil resource.
            auto Read = Command;
            Read.Target = &Snapshot;
            auto& Region = Read.Region;
            Region.dstSubresource.mipLevel = 0;
            Region.srcOffsets[0] = {};
            Region.srcOffsets[1].x = Snapshot.Size.width;
            Region.srcOffsets[1].y = Snapshot.Size.height;
            Region.srcOffsets[1].z = 1;
            Region.dstOffsets[0] = Region.srcOffsets[0];
            Region.dstOffsets[1] = Region.srcOffsets[1];
            Result = BlitImage(Read);
        }
        else
        {
            TextureCopy Copy;
            Copy.Source = Source;
            Copy.Target = &Snapshot;
            Copy.Region.srcSubresource.mipLevel = From;
            Copy.Region.extent = { Snapshot.Size.width, Snapshot.Size.height,
                Snapshot.Slices };
            Result = CopyRegion(Copy);
        }
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        Source = &Snapshot;
        Operation.Source = Source;
        Operation.Region.srcSubresource.mipLevel = 0;
    }
    auto Aspects = Operation.Region.srcSubresource.aspectMask;
    if (Command.Target->Stencil() && (!Source->Depth() ||
        (Source->Stencil() && (Aspects & VK_IMAGE_ASPECT_STENCIL_BIT))))
    {
        // SM4 cannot export stencil. First zero the destination rectangle,
        // then set each bit with an independent native stencil write mask.
        for (uint32_t N = 0; N <= 8; ++N)
        {
            auto Mask = N ? 1u << (N - 1) : 0u;
            auto Status = ::DrawTexture(*Source, *Command.Target, &Operation,
                nullptr, 0, Mask, {}, VK_IMAGE_ASPECT_STENCIL_BIT);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
        }
        Trace("Stencil bitplanes=8");
        if (!(Aspects & VK_IMAGE_ASPECT_DEPTH_BIT))
        {
            return Complete(Command.Target->Device->Native);
        }
    }
    VkResult Result = ::DrawTexture(*Source, *Command.Target, &Operation);
    return Result == VK_SUCCESS ? Complete(Command.Target->Device->Native) :
        Result;
}

// Publish the packed precision after rasterization, before a later draw
// can blend or sample the result. Use a distinct read-only snapshot.
VkResult Yukari::RoundTargets(GraphicsState const& State)
{
    for (uint32_t I = 0; I < State.Pass->ColorCount; ++I)
    {
        auto Index = State.Pass->Ref(I).attachment;
        if (Index == VK_ATTACHMENT_UNUSED)
        {
            continue;
        }
        auto& Target = State.Target(Index);
        auto Image = Target.Image;
        if (!Packed16(Image->Format))
        {
            continue;
        }
        auto Size = Image->Extent(Target.Level);
        VkResult Result;
        if (Image->Samples == VK_SAMPLE_COUNT_1_BIT)
        {
            Blit Operation;
            Operation.Source = Operation.Target = Image;
            auto& Region = Operation.Region;
            Region.srcSubresource.mipLevel = Target.Level;
            Region.dstSubresource.mipLevel = Target.Level;
            auto Z = Image->Volume ? static_cast<int32_t>(Target.Slice) : 0;
            Region.dstOffsets[0] = Region.srcOffsets[0] = { 0, 0, Z };
            Region.dstOffsets[1] = Region.srcOffsets[1] = {
                static_cast<int32_t>(Size.width),
                static_cast<int32_t>(Size.height), Z + 1 };
            Result = BlitImage(Operation);
        }
        else
        {
            VkImage_T Peer;
            Peer.Device = Image->Device;
            Peer.Format = Image->Format;
            Peer.Size = Size;
            Peer.Samples = Image->Samples;
            Result = CreateTexture(Peer);
            TextureCopy Copy;
            Copy.Source = Image;
            Copy.Target = &Peer;
            Copy.Region.extent = { Size.width, Size.height, 1 };
            if (Result == VK_SUCCESS)
            {
                Result = ResolveImage(Copy);
            }
            if (Result == VK_SUCCESS)
            {
                std::swap(Copy.Source, Copy.Target);
                Result = ResolveImage(Copy);
            }
        }
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    return VK_SUCCESS;
}

namespace
{
    VkImage_T RawMip(VkImage_T const& Image, uint32_t Level)
    {
        VkImage_T Raw;
        Raw.Device = Image.Device;
        Raw.Format = Image.Bytes() == 8 ? VK_FORMAT_R32G32_UINT :
            VK_FORMAT_R32G32B32A32_UINT;
        Raw.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        Raw.Size = Image.Footprint(Level);
        Raw.Texture = Image.Blocks[Level];
        return Raw;
    }

    VkResult CreateBacking(VkImage_T& Image)
    {
        if (Image.Volume)
        {
            return Yukari::CreateVolume(Image);
        }
        auto Status = Yukari::CreateTexture(Image);
        if (Status != VK_SUCCESS || !Yukari::Etc(Image.Format))
        {
            return Status;
        }
        for (uint32_t I = 0; I < Image.Levels; ++I)
        {
            auto Raw = RawMip(Image, I);
            Status = Yukari::CreateTexture(Raw);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
            Image.Blocks[I] = Raw.Texture;
        }
        return VK_SUCCESS;
    }

    // Transfers address blocks. A fragment decodes its own pixel from the
    // original words and the scissor clips the final, incomplete block.
    VkResult DecodeBlocks(VkImage_T* Image, VkImage_T& Raw, uint32_t Mip,
        VkRect2D Blocks)
    {
        auto Size = Image->Extent(Mip);
        auto Offset = Blocks.offset;
        auto Count = Blocks.extent;
        Yukari::Blit Operation;
        Operation.Decode = true;
        Operation.Source = &Raw;
        Operation.Target = Image;
        auto& Region = Operation.Region;
        Region.dstSubresource.mipLevel = Mip;
        Region.srcOffsets[0] = { Offset.x, Offset.y, 0 };
        Region.srcOffsets[1] = { Offset.x + static_cast<int32_t>(Count.width),
            Offset.y + static_cast<int32_t>(Count.height), 1 };
        Region.dstOffsets[0] = { Offset.x * 4, Offset.y * 4, 0 };
        Region.dstOffsets[1] = {
            std::min(Region.srcOffsets[1].x * 4, static_cast<int>(Size.width)),
            std::min(Region.srcOffsets[1].y * 4, static_cast<int>(Size.height)),
            1 };
        Yukari::Trace("ETC decode format=%u mip=%u blocks=%ux%u offset=%d,%d",
            Image->Format, Mip, Count.width, Count.height, Offset.x, Offset.y);
        return Yukari::BlitImage(Operation);
    }

    VkResult TransferBlocks(Yukari::ImageCopy const& Copy)
    {
        // The native texture has one level. Several logical mips can
        // share the same block dimensions, even within a single layer.
        Yukari::Trace("ETC transfer mip=%u layerOffset=%u bufferOffset=%u",
            Copy.Level, Copy.Image->Offset, Copy.Offset);
        auto Raw = RawMip(*Copy.Image, Copy.Level);
        auto Part = Copy;
        Part.Image = &Raw;
        Part.Level = 0;
        auto Result = Yukari::TransferPixels(Part);
        return Result != VK_SUCCESS || Copy.Read ? Result :
            DecodeBlocks(Copy.Image, Raw, Copy.Level, Copy.Region);
    }

    // A compressed block and an equally sized uint vector have identical
    // native representations. Copy encoded bits without a host round trip.
    VkResult CopyBlocks(Yukari::TextureCopy Copy)
    {
        auto& Region = Copy.Region;
        auto Target = Copy.Target;
        auto Level = Region.dstSubresource.mipLevel;
        VkImage_T From;
        VkImage_T To;
        if (Yukari::Etc(Copy.Source->Format))
        {
            From = RawMip(*Copy.Source, Region.srcSubresource.mipLevel);
            Region.srcSubresource.mipLevel = 0;
            Region.srcOffset.x /= 4;
            Region.srcOffset.y /= 4;
            Region.extent.width = Copy.Source->Units(Region.extent.width);
            Region.extent.height = Copy.Source->Units(Region.extent.height);
            Copy.Source = &From;
        }
        if (Yukari::Etc(Target->Format))
        {
            To = RawMip(*Target, Level);
            Region.dstSubresource.mipLevel = 0;
            Region.dstOffset.x /= 4;
            Region.dstOffset.y /= 4;
            Copy.Target = &To;
        }
        auto Result = Yukari::CopyRegion(Copy);
        if (Result != VK_SUCCESS || !Yukari::Etc(Target->Format))
        {
            return Result;
        }
        return DecodeBlocks(Target, To, Level,
            { { Region.dstOffset.x, Region.dstOffset.y },
                { Region.extent.width, Region.extent.height } });
    }

    VkResult TransferPacked(Yukari::ImageCopy const& Copy)
    {
        auto Image = Copy.Image;
        VkImage_T Words;
        Words.Device = Image->Device;
        Words.Format = VK_FORMAT_R16_UINT;
        Words.Size = Copy.Region.extent;
        Words.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        auto Result = Yukari::CreateTexture(Words);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        Yukari::ImageCopy Host = Copy;
        Host.Image = &Words;
        Host.Region.offset = {};
        Host.Level = Host.Slice = 0;
        if (!Copy.Read)
        {
            Result = Yukari::TransferPixels(Host);
            if (Result != VK_SUCCESS)
            {
                return Result;
            }
        }
        Yukari::Blit Operation;
        Operation.Words = true;
        Operation.Source = Copy.Read ? Image : &Words;
        Operation.Target = Copy.Read ? &Words : Image;
        auto& Region = Operation.Region;
        auto& Sub = Copy.Read ? Region.srcSubresource : Region.dstSubresource;
        Sub.mipLevel = Copy.Level;
        auto Origin = Copy.Region.offset;
        auto Box = Copy.Read ? Region.srcOffsets : Region.dstOffsets;
        Box[0] = { Origin.x, Origin.y, static_cast<int32_t>(Copy.Slice) };
        for (auto Range : { Region.srcOffsets, Region.dstOffsets })
        {
            Range[1] = { Range[0].x + static_cast<int32_t>(Words.Size.width),
                Range[0].y + static_cast<int32_t>(Words.Size.height),
                Range[0].z + 1 };
        }
        Result = Yukari::BlitImage(Operation);
        return Result == VK_SUCCESS && Copy.Read ?
            Yukari::TransferPixels(Host) : Result;
    }

    // FL10_0 does not allow a depth/stencil resource as a copy destination.
    // Sample the matching R16 or R32 view and write only the DSV rectangle.
    VkResult CopyDepth(Yukari::TextureCopy const& Copy)
    {
        Yukari::Blit Blit;
        Blit.Source = Copy.Source;
        Blit.Target = Copy.Target;
        auto& Region = Blit.Region;
        Region.srcSubresource = Copy.Region.srcSubresource;
        Region.dstSubresource = Copy.Region.dstSubresource;
        Region.srcOffsets[0] = Copy.Region.srcOffset;
        Region.dstOffsets[0] = Copy.Region.dstOffset;
        int32_t Width = static_cast<int32_t>(Copy.Region.extent.width);
        int32_t Height = static_cast<int32_t>(Copy.Region.extent.height);
        Region.srcOffsets[1] = { Copy.Region.srcOffset.x + Width,
            Copy.Region.srcOffset.y + Height, 1 };
        Region.dstOffsets[1] = { Copy.Region.dstOffset.x + Width,
            Copy.Region.dstOffset.y + Height, 1 };
        return Yukari::BlitImage(Blit);
    }

    VkResult UploadDepth(Yukari::ImageCopy const& Copy)
    {
        VkImage_T Source;
        Source.Device = Copy.Image->Device;
        Source.Format = Copy.Stencil ? VK_FORMAT_R8_UINT :
            Copy.Image->Stencil() ? VK_FORMAT_D32_SFLOAT : Copy.Image->Format;
        Source.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        Source.Size = Copy.Region.extent;
        VkResult Result = Yukari::CreateTexture(Source);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        auto Upload = Copy;
        Upload.Image = &Source;
        Upload.Level = 0;
        Upload.Region.offset = {};
        Result = Yukari::TransferPixels(Upload);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        Yukari::TextureCopy Transfer;
        Transfer.Source = &Source;
        Transfer.Target = Copy.Image;
        Transfer.Region.dstSubresource.mipLevel = Copy.Level;
        Transfer.Region.dstOffset = { Copy.Region.offset.x,
            Copy.Region.offset.y, 0 };
        Transfer.Region.extent = { Source.Size.width, Source.Size.height, 1 };
        return ::CopyDepth(Transfer);
    }
}

VkResult Yukari::CopyImage(ImageCopy const& Copy)
{
    auto Image = Copy.Image;
    auto Size = Copy.Region.extent;
    auto Written = Copy.Read ? (Size.height - 1) * Copy.Pitch +
        Size.width * Copy.Unit() : 0;
    if (Copy.Memory->AccessMirror(Copy.Offset, Written) != VK_SUCCESS)
    {
        return VK_ERROR_DEVICE_LOST;
    }
    if (Etc(Image->Format))
    {
        return ::TransferBlocks(Copy);
    }
    if (Packed16(Image->Format))
    {
        return ::TransferPacked(Copy);
    }
    if (Image->Volume && !BgraOrder(Image->Format))
    {
        return TransferVolume(Copy);
    }
    if (Image->Linear && Copy.Read)
    {
        // A coherent mapping can change at any time before submission.
        ImageCopy Upload = Copy;
        Upload.Read = false;
        Upload.Memory = Image->Memory;
        Upload.Pitch = Image->Size.width * Image->Bytes();
        Upload.Offset = Image->Offset + Copy.Region.offset.y * Upload.Pitch +
            Copy.Region.offset.x * Image->Bytes();
        VkResult Result = TransferImagePixels(Upload);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    if (Image->Linear && !Copy.Read)
    {
        // Linear destinations have a host-visible backing store. Publish
        // only the written region, preserving surrounding mapped bytes.
        auto Result = Image->Depth() ? ::UploadDepth(Copy) :
            TransferImagePixels(Copy);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        ImageCopy Read = Copy;
        Read.Read = true;
        Read.Memory = Image->Memory;
        Read.Pitch = Image->Size.width * Image->Bytes();
        Read.Offset = Image->Offset + Copy.Region.offset.y * Read.Pitch +
            Copy.Region.offset.x * Image->Bytes();
        return TransferImagePixels(Read);
    }
    if (Image->Depth() && !Copy.Read)
    {
        return ::UploadDepth(Copy);
    }
    return TransferImagePixels(Copy);
}

// A mapped linear image has Vulkan byte order even on a device storing
// BGRA in an RGBA texture. Convert on both sides of the native boundary,
// without re-uploading stale host bytes after an image clear or copy.
VkResult Yukari::TransferImagePixels(ImageCopy const& Copy)
{
    auto Image = Copy.Image;
    if (!BgraOrder(Image->Format) ||
        (!Image->Volume && Image->Device->PhysicalDevice->Bgra))
    {
        return TransferPixels(Copy);
    }
    VkImage_T Source;
    Source.Device = Image->Device;
    Source.Format = VK_FORMAT_R8G8B8A8_UNORM;
    Source.Size = Copy.Region.extent;
    Source.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    VkImage_T Target = Source;
    Target.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkResult Result = CreateTexture(Source);
    if (Result != VK_SUCCESS)
    {
        return Result;
    }
    Result = CreateTexture(Target);
    if (Result != VK_SUCCESS)
    {
        return Result;
    }
    ImageCopy Host = Copy;
    Host.Image = Copy.Read ? &Target : &Source;
    Host.Region.offset = {};
    Host.Level = 0;
    if (Image->Volume)
    {
        // Neither API guarantees BGRA volumes or cross-dimension copies.
        // Stage the raw W slice through the image mirror, not the source
        // buffer. The same UNORM shader permutes bytes even for sRGB.
        ImageCopy Raw = Copy;
        Raw.Memory = Image->Memory;
        Raw.Pitch = Source.Size.width * 4;
        Raw.Offset = Image->MipOffset(Copy.Level) +
            Copy.Slice * Raw.Pitch * Source.Size.height;
        ImageCopy Plane = Host;
        Plane.Image = Copy.Read ? &Source : &Target;
        Plane.Memory = Raw.Memory;
        Plane.Pitch = Raw.Pitch;
        Plane.Offset = Raw.Offset;
        Plane.Read = !Copy.Read;
        if (Copy.Read)
        {
            Result = TransferVolume(Raw);
        }
        if (Result == VK_SUCCESS)
        {
            Result = TransferPixels(Copy.Read ? Plane : Host);
        }
        if (Result == VK_SUCCESS)
        {
            Result = ::DrawTexture(Source, Target, nullptr);
        }
        if (Result == VK_SUCCESS)
        {
            Result = TransferPixels(Copy.Read ? Host : Plane);
        }
        return Result == VK_SUCCESS && !Copy.Read ? TransferVolume(Raw) :
            Result;
    }
    TextureCopy Gpu = {};
    Gpu.Source = Copy.Read ? Image : &Target;
    Gpu.Target = Copy.Read ? &Source : Image;
    auto& Region = Gpu.Region;
    Region.extent = { Source.Size.width, Source.Size.height, 1 };
    auto& Offset = Copy.Read ? Region.srcOffset : Region.dstOffset;
    Offset = { Copy.Region.offset.x, Copy.Region.offset.y, 0 };
    auto& Layer = Copy.Read ? Region.srcSubresource : Region.dstSubresource;
    Layer.mipLevel = Copy.Level;
    Result = Copy.Read ? CopyRegion(Gpu) : TransferPixels(Host);
    if (Result == VK_SUCCESS)
    {
        Result = ::DrawTexture(Source, Target, nullptr);
    }
    if (Result != VK_SUCCESS)
    {
        return Result;
    }
    return Copy.Read ? TransferPixels(Host) : CopyRegion(Gpu);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(
    VkDevice device,
    VkImageCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkImage* pImage)
{
    *pImage = VK_NULL_HANDLE;
    VkImageFormatProperties Caps = {};
    Yukari::ImageOptions Options;
    VkResult Result = Options.Query(
        device->PhysicalDevice,
        pCreateInfo->format,
        pCreateInfo->imageType,
        pCreateInfo->tiling,
        pCreateInfo->usage,
        pCreateInfo->flags,
        pCreateInfo->pNext,
        Caps);
    if (Result != VK_SUCCESS || !pCreateInfo->extent.width ||
        !pCreateInfo->extent.height || !pCreateInfo->extent.depth ||
        pCreateInfo->extent.depth > Caps.maxExtent.depth ||
        pCreateInfo->extent.width > Caps.maxExtent.width ||
        pCreateInfo->extent.height > Caps.maxExtent.height ||
        !pCreateInfo->mipLevels || pCreateInfo->mipLevels > Caps.maxMipLevels ||
        ((pCreateInfo->extent.width | pCreateInfo->extent.height |
            pCreateInfo->extent.depth) >> (pCreateInfo->mipLevels - 1)) == 0 ||
        ((pCreateInfo->flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) &&
            (pCreateInfo->extent.width != pCreateInfo->extent.height ||
                pCreateInfo->arrayLayers < 6)) ||
        !pCreateInfo->arrayLayers ||
        pCreateInfo->arrayLayers > Caps.maxArrayLayers ||
        !(pCreateInfo->samples & Caps.sampleCounts) ||
        (pCreateInfo->samples != VK_SAMPLE_COUNT_1_BIT &&
            (pCreateInfo->samples != VK_SAMPLE_COUNT_4_BIT ||
                pCreateInfo->mipLevels != 1)) ||
        pCreateInfo->sharingMode != VK_SHARING_MODE_EXCLUSIVE ||
        (pCreateInfo->initialLayout != VK_IMAGE_LAYOUT_UNDEFINED &&
            pCreateInfo->initialLayout != VK_IMAGE_LAYOUT_PREINITIALIZED))
    {
        Yukari::Trace("Image unsupported: format=%u usage=0x%X tiling=%u "
            "levels=%u layers=%u flags=0x%X", pCreateInfo->format,
            pCreateInfo->usage, pCreateInfo->tiling, pCreateInfo->mipLevels,
            pCreateInfo->arrayLayers, pCreateInfo->flags);
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    }
    uint32_t Layers = pCreateInfo->arrayLayers;
    auto Image = Yukari::Allocate<VkImage_T>(pAllocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, (Layers - 1) * sizeof(VkImage_T));
    if (!Image)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Image->Device = device;
    Image->Format = pCreateInfo->format;
    Image->Size = { pCreateInfo->extent.width, pCreateInfo->extent.height };
    // Native bind flags must cover both planes. Vulkan operations and
    // views use the selected aspect's permissions, not this union.
    Image->Options = Options;
    Image->Usage = pCreateInfo->usage | Options.StencilUsage;
    Image->Flags = pCreateInfo->flags;
    Image->Initial = pCreateInfo->initialLayout;
    Image->Samples = pCreateInfo->samples;
    Image->Linear = pCreateInfo->tiling == VK_IMAGE_TILING_LINEAR;
    Image->Volume = pCreateInfo->imageType == VK_IMAGE_TYPE_3D;
    Image->SliceViews = (pCreateInfo->flags &
        VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT) != 0;
    Image->SingleRow = pCreateInfo->imageType == VK_IMAGE_TYPE_1D;
    Image->Cube = (pCreateInfo->flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT)
        != 0;
    Image->Mutable = (pCreateInfo->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)
        != 0;
    Image->Slices = pCreateInfo->extent.depth;
    Image->Levels = pCreateInfo->mipLevels;
    for (uint32_t Level = 0; Level < Image->Levels; ++Level)
    {
        Image->Layouts[Level] = pCreateInfo->initialLayout;
        Image->StencilLayouts[Level] = pCreateInfo->initialLayout;
    }
    for (uint32_t N = 1; N < Layers; ++N)
    {
        ::new (Image->Layer(N)) VkImage_T(*Image);
    }
    Image->Layers = Layers;
    *pImage = Yukari::ToHandle<VkImage>(Image);
    VkMemoryRequirements Requirements = {};
    ::vkGetImageMemoryRequirements(device, *pImage, &Requirements);
    if (Requirements.size > Caps.maxResourceSize)
    {
        Yukari::Trace("Image capacity rejected bytes=%llu limit=%llu",
            Requirements.size, Caps.maxResourceSize);
        ::vkDestroyImage(device, *pImage, pAllocator);
        *pImage = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyImage(
    VkDevice device,
    VkImage image,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    auto Image = Yukari::FromHandle<VkImage_T>(image);
    if (Image)
    {
        for (uint32_t N = 1; N < Image->Layers; ++N)
        {
            Image->Layer(N)->~VkImage_T();
        }
        Yukari::Free(Image, pAllocator);
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements(
    VkDevice device,
    VkImage image,
    VkMemoryRequirements* pMemoryRequirements)
{
    UNREFERENCED_PARAMETER(device);
    auto Image = Yukari::FromHandle<VkImage_T>(image);
    // Compute the complete chain before multiplying by the layer count.
    // A valid combination of independent dimension limits can exceed 4 GiB.
    VkDeviceSize Bytes = 0;
    for (uint32_t N = 0; N < Image->Levels; ++N)
    {
        auto Mip = Image->Footprint(N);
        Bytes += VkDeviceSize(Mip.width) * Mip.height * Image->Bytes() *
            Image->Planes(N);
    }
    pMemoryRequirements->size = ((Bytes + 3) & ~VkDeviceSize(3)) *
        Image->Layers * Image->Samples;
    pMemoryRequirements->alignment = 4;
    // Ordinary optimal images can use either buffer-compatible type.
    auto Bits = 1u << Yukari::VisibleMemory;
    if (!Image->Linear)
    {
        Bits |= 1u << Yukari::LocalMemory;
        if (Image->Usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT)
        {
            Bits |= 1u << Yukari::LazyMemory;
        }
    }
    pMemoryRequirements->memoryTypeBits = Bits;
}

VKAPI_ATTR void VKAPI_CALL vkGetImageSparseMemoryRequirements(
    VkDevice device,
    VkImage image,
    uint32_t* pSparseMemoryRequirementCount,
    VkSparseImageMemoryRequirements* pSparseMemoryRequirements)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(image);
    UNREFERENCED_PARAMETER(pSparseMemoryRequirements);
    // No image accepted by vkCreateImage has sparse residency.
    *pSparseMemoryRequirementCount = 0;
}

VKAPI_ATTR void VKAPI_CALL vkGetImageSubresourceLayout(
    VkDevice device,
    VkImage image,
    VkImageSubresource const* pSubresource,
    VkSubresourceLayout* pLayout)
{
    UNREFERENCED_PARAMETER(device);
    auto Image = Yukari::FromHandle<VkImage_T>(image);
    *pLayout = {};
    if (Image->Linear && !pSubresource->mipLevel && !pSubresource->arrayLayer)
    {
        pLayout->rowPitch = Image->Size.width * Image->Bytes();
        pLayout->size = pLayout->rowPitch * Image->Size.height;
        pLayout->depthPitch = pLayout->size;
        pLayout->arrayPitch = pLayout->size;
        Yukari::Trace("Linear image rowPitch=%u",
            static_cast<uint32_t>(pLayout->rowPitch));
    }
}

VkResult Yukari::CopyTexture(TextureCopy const& Copy)
{
    auto Source = Copy.Source;
    auto Target = Copy.Target;
    auto const& Region = Copy.Region;
    auto Size = Region.extent;
    bool Blocks = Etc(Source->Format) || Etc(Target->Format);
    auto Raw = [](VkFormat Format)
    {
        return Etc(Format) || Format == VK_FORMAT_R32G32_UINT ||
            Format == VK_FORMAT_R32G32B32A32_UINT;
    };
    bool Slices = Source->Volume != Target->Volume;
    if (!Slices && Blocks && Raw(Source->Format) && Raw(Target->Format) &&
        Source != Target && !Source->Linear && !Target->Linear)
    {
        return ::CopyBlocks(Copy);
    }
    if (Slices || Blocks || Source->Format != Target->Format)
    {
        // D3D copies require matching resource dimensions and families. Use
        // a completed, bit-preserving staging transfer per plane. For ETC
        // this copies encoded words, never the decoded sampling texture.
        ImageCopy Part;
        Part.Region.extent = { Source->Units(Size.width),
            Source->Units(Size.height) };
        Part.Pitch = Part.Region.extent.width * Source->Bytes();
        // Never use a linear mapping or another image's alias as scratch.
        VkDeviceMemory_T Scratch;
        Scratch.HostVisible = true;
        Scratch.Size = Part.Pitch * Part.Region.extent.height;
        Scratch.Host = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
            Scratch.Size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!Scratch.Host)
        {
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        Part.Memory = &Scratch;
        for (uint32_t Z = 0; Z < Size.depth; ++Z)
        {
            for (uint32_t Step = 0; Step < 2; ++Step)
            {
                Part.Read = !Step;
                Part.Image = Step ? Target : Source;
                Part.Level = Step ? Region.dstSubresource.mipLevel :
                    Region.srcSubresource.mipLevel;
                auto At = Step ? Region.dstOffset : Region.srcOffset;
                auto Block = Etc(Part.Image->Format) ? 4 : 1;
                Part.Region.offset = { At.x / Block, At.y / Block };
                Part.Slice = At.z + Z;
                auto Result = CopyImage(Part);
                if (Result != VK_SUCCESS)
                {
                    return Result;
                }
            }
        }
        return VK_SUCCESS;
    }
    if (Source->Linear)
    {
        // Read from the mapped row layout at submission, not the texture
        // that may predate the last coherent host write.
        ImageCopy Upload;
        Upload.Image = Target;
        Upload.Level = Region.dstSubresource.mipLevel;
        Upload.Memory = Source->Memory;
        Upload.Pitch = Source->Size.width * Source->Bytes();
        Upload.Offset = Source->Offset + Region.srcOffset.y * Upload.Pitch +
            Region.srcOffset.x * Source->Bytes();
        Upload.Region = { { Region.dstOffset.x, Region.dstOffset.y },
            { Size.width, Size.height } };
        return CopyImage(Upload);
    }
    if (Target->Linear)
    {
        // The tightly packed host allocation is the linear image. Transfer
        // directly from the native source using its GPU staging readback.
        ImageCopy Read = {};
        Read.Image = Source;
        Read.Level = Region.srcSubresource.mipLevel;
        Read.Memory = Target->Memory;
        Read.Pitch = Target->Size.width * Target->Bytes();
        Read.Offset = Target->Offset + Region.dstOffset.y * Read.Pitch +
            Region.dstOffset.x * Target->Bytes();
        Read.Read = true;
        Read.Region = { { Region.srcOffset.x, Region.srcOffset.y },
            { Size.width, Size.height } };
        return CopyImage(Read);
    }
    if (Source->Samples != VK_SAMPLE_COUNT_1_BIT)
    {
        return ResolveImage(Copy);
    }
    if (!Source->Depth())
    {
        if (Source == Target && Region.srcSubresource.mipLevel ==
            Region.dstSubresource.mipLevel)
        {
            // Even disjoint rectangles cannot use the same D3D subresource
            // on both sides of CopySubresourceRegion. This includes distinct
            // Vulkan handles resolving to the same alias backing.
            VkImage_T Scratch;
            Scratch.Device = Source->Device;
            Scratch.Format = Source->Format;
            Scratch.Size = { Size.width, Size.height };
            Scratch.Usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            auto Status = CreateTexture(Scratch);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
            auto Part = Copy;
            Part.Target = &Scratch;
            Part.Region.dstOffset = {};
            Part.Region.dstSubresource.mipLevel = 0;
            Status = CopyRegion(Part);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
            Part = Copy;
            Part.Source = &Scratch;
            Part.Region.srcOffset = {};
            Part.Region.srcSubresource.mipLevel = 0;
            return CopyRegion(Part);
        }
        return CopyRegion(Copy);
    }
    return ::CopyDepth(Copy);
}

// Consistency requires identical creation parameters and the same start
// of the allocation range, not just an overlapping span or a compatible
// DXGI format. This ICD accepts exclusive sharing and one device index.
static bool SameImageBinding(
    VkImage_T const& Bound,
    VkImage_T const& Image,
    VkDeviceSize Offset)
{
    return Bound.Offset == Offset && Bound.Flags == Image.Flags &&
        Bound.Format == Image.Format && Bound.Usage == Image.Usage &&
        Bound.Options.DepthUsage == Image.Options.DepthUsage &&
        Bound.Options.StencilUsage == Image.Options.StencilUsage &&
        Bound.Options.Formats.Count == Image.Options.Formats.Count &&
        Bound.Options.Formats.Allowed == Image.Options.Formats.Allowed &&
        Bound.Linear == Image.Linear && Bound.Initial == Image.Initial &&
        Bound.SingleRow == Image.SingleRow && Bound.Volume == Image.Volume &&
        Bound.Size.width == Image.Size.width &&
        Bound.Size.height == Image.Size.height &&
        Bound.Slices == Image.Slices && Bound.Levels == Image.Levels &&
        Bound.Layers == Image.Layers &&
        Bound.Samples == Image.Samples;
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory(
    VkDevice device,
    VkImage image,
    VkDeviceMemory memory,
    VkDeviceSize memoryOffset)
{
    auto Image = Yukari::FromHandle<VkImage_T>(image);
    auto Memory = Yukari::FromHandle<VkDeviceMemory_T>(memory);
    VkMemoryRequirements Requirements = {};
    ::vkGetImageMemoryRequirements(device, image, &Requirements);
    if (Image->Device != device || Image->Texture || Image->Backing ||
        Memory->Device != device || Memory->DedicatedBuffer ||
        (Memory->DedicatedImage &&
            (Memory->DedicatedImage != image || memoryOffset)) ||
        (Memory->Lazy && !(Requirements.memoryTypeBits &
            (1u << Yukari::LazyMemory))) ||
        (Image->Linear && !Memory->HostVisible) ||
        memoryOffset % Requirements.alignment ||
        memoryOffset >= Memory->Size ||
        Requirements.size > Memory->Size - memoryOffset)
    {
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    auto Handle = Image;
    std::unique_lock<std::mutex> Lock;
    std::shared_ptr<VkImage_T[]> Backing;
    if (Memory->Lazy || (Image->Flags & VK_IMAGE_CREATE_ALIAS_BIT))
    {
        Lock = std::unique_lock<std::mutex>(Memory->ImageMutex);
    }
    if (Memory->Lazy)
    {
        // Commit only the attachment's range. Committing a shared page
        // again preserves its contents, including a live image alias.
        if (!::VirtualAlloc(Memory->Host + memoryOffset,
            static_cast<SIZE_T>(Requirements.size), MEM_COMMIT, PAGE_READWRITE))
        {
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        Yukari::Trace("Transient backing offset=%llu bytes=%llu format=%u",
            memoryOffset, Requirements.size, Image->Format);
    }
    if (Image->Flags & VK_IMAGE_CREATE_ALIAS_BIT)
    {
        auto& Aliases = Memory->ImageAliases;
        for (size_t N = 0; N < Aliases.size();)
        {
            auto Existing = Aliases[N].lock();
            if (!Existing)
            {
                if (N + 1 != Aliases.size())
                {
                    Aliases[N] = std::move(Aliases.back());
                }
                Aliases.pop_back();
                continue;
            }
            if (::SameImageBinding(Existing[0], *Image, memoryOffset))
            {
                Image->Backing = std::move(Existing);
                Yukari::Trace("Image alias shared offset=%llu bytes=%llu",
                    memoryOffset, Requirements.size);
                return VK_SUCCESS;
            }
            ++N;
        }
        try
        {
            // Do not depend on the lifetime or allocation callbacks of the
            // first VkImage handle. Only live handles retain the textures.
            Backing.reset(new VkImage_T[Image->Layers]);
            for (uint32_t N = 0; N < Image->Layers; ++N)
            {
                Backing[N] = *Image->Layer(N);
            }
            Image = Backing.get();
            Aliases.emplace_back(Backing);
        }
        catch (std::bad_alloc const&)
        {
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    }
    // Each array slice owns a native mip chain. Never allocate an array's
    // full logical byte count in a single FL10_0 buffer or texture.
    auto Stride = Requirements.size / Image->Layers;
    for (uint32_t N = 0; N < Image->Layers; ++N)
    {
        VkResult Result = ::CreateBacking(*Image->Layer(N));
        if (Result != VK_SUCCESS)
        {
            for (uint32_t K = 0; K <= N; ++K)
            {
                for (auto& Block : Image->Layer(K)->Blocks)
                {
                    Block.Reset();
                }
                Image->Layer(K)->Target.Reset();
                Image->Layer(K)->Texture.Reset();
            }
            return Result;
        }
    }
    for (uint32_t N = 0; N < Image->Layers; ++N)
    {
        auto Layer = Image->Layer(N);
        Layer->Memory = Memory;
        Layer->Offset = static_cast<uint32_t>(memoryOffset);
        memoryOffset += Stride;
    }
    if (Image->Layers > 1)
    {
        Yukari::Trace("Image backing layers=%u stride=%llu end=%llu",
            Image->Layers, Stride, memoryOffset);
    }
    if (Backing)
    {
        Handle->Backing = std::move(Backing);
        Yukari::Trace("Image alias created offset=%u bytes=%llu",
            Image->Offset, Requirements.size);
    }
    if (Memory->DedicatedImage)
    {
        Yukari::Trace("Dedicated image bound bytes=%llu", Requirements.size);
    }
    Yukari::Trace("Bind image format=%u %ux%u offset=%u levels=%u layers=%u",
        Image->Format, Image->Size.width, Image->Size.height, Image->Offset,
        Image->Levels, Image->Layers);
    return VK_SUCCESS;
}

// A Vulkan compatibility class can span multiple unrelated DXGI type
// families. Transfer the exact mip bytes, not converted color values.
VkResult Yukari::CopyView(VkImage_T& From, VkImage_T& To, uint32_t Level)
{
    auto Size = From.Extent(Level);
    if (Etc(From.Format))
    {
        TextureCopy Copy;
        Copy.Source = &From;
        Copy.Target = &To;
        Copy.Region.srcSubresource.mipLevel = Level;
        Copy.Region.dstSubresource.mipLevel = Level;
        Copy.Region.extent = { Size.width, Size.height, 1 };
        return CopyTexture(Copy);
    }
    if (From.Depth() && (To.Format == VK_FORMAT_R32_UINT ||
        (To.Format == VK_FORMAT_R32_SFLOAT &&
            From.Samples == VK_SAMPLE_COUNT_4_BIT)))
    {
        Blit Read;
        Read.Source = &From;
        Read.Target = &To;
        Read.Filter = VK_FILTER_NEAREST;
        Read.Region.srcSubresource.mipLevel = Level;
        Read.Region.dstSubresource.mipLevel = Level;
        Read.Region.srcOffsets[1] = { static_cast<int32_t>(Size.width),
            static_cast<int32_t>(Size.height), 1 };
        Read.Region.dstOffsets[1] = Read.Region.srcOffsets[1];
        auto Status = ::DrawTexture(From, To, &Read);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        Trace("Aspect sample format=%u count=%u mip=%u", To.Format,
            From.Samples, Level);
        return Complete(From.Device->Native);
    }
    if (From.Samples != VK_SAMPLE_COUNT_1_BIT)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    ImageCopy Copy;
    Copy.Memory = From.Memory;
    Copy.Pitch = Size.width * From.Bytes();
    Copy.Level = Level;
    Copy.Region.extent = Size;
    for (uint32_t Z = 0; Z < From.Planes(Level); ++Z)
    {
        Copy.Offset = From.MipOffset(Level) + Z * Size.height * Copy.Pitch;
        Copy.Slice = Z;
        Copy.Read = true;
        Copy.Image = &From;
        auto Result = CopyImage(Copy);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
        Copy.Read = false;
        Copy.Image = &To;
        Result = CopyImage(Copy);
        if (Result != VK_SUCCESS)
        {
            return Result;
        }
    }
    Trace("View copy format=%u to=%u level=%u bytes=%u", From.Format,
        To.Format, Level, Size.height * Copy.Pitch * From.Planes(Level));
    return VK_SUCCESS;
}

VkResult Yukari::RefreshView(VkImageView_T const& View)
{
    if (View.Source()->Linear)
    {
        // The last coherent write may have happened after recording. The
        // entire linear mip is tightly packed in the mapped allocation.
        ImageCopy Copy;
        Copy.Image = View.Image;
        Copy.Memory = View.Source()->Memory;
        Copy.Pitch = View.Image->Size.width * View.Image->Bytes();
        Copy.Offset = View.Source()->Offset;
        Copy.Region.extent = View.Image->Size;
        Trace("Linear sample offset=%u pitch=%u", Copy.Offset, Copy.Pitch);
        return TransferImagePixels(Copy);
    }
    if (View.Original)
    {
        for (uint32_t N = 0; N < View.Layers; ++N)
        {
            for (uint32_t I = 0; I < View.Count; ++I)
            {
                auto Result = CopyView(*View.Original->Layer(N),
                    *View.Image->Layer(N), View.Base + I);
                if (Result != VK_SUCCESS)
                {
                    return Result;
                }
            }
        }
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(
    VkDevice device,
    VkImageViewCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkImageView* pView)
{
    *pView = VK_NULL_HANDLE;
    auto Image = VkImage_T::Bound(pCreateInfo->image);
    auto const& Range = pCreateInfo->subresourceRange;
    auto const& Mapping = pCreateInfo->components;
    VkComponentSwizzle Channels[] = { Mapping.r, Mapping.g, Mapping.b,
        Mapping.a };
    uint32_t Packed = 0;
    for (uint32_t I = 0; I < 4; ++I)
    {
        auto Lane = static_cast<uint32_t>(Channels[I]);
        if (Lane > VK_COMPONENT_SWIZZLE_A)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        if (Lane != VK_COMPONENT_SWIZZLE_R + I)
        {
            Packed |= Lane << (3 * I);
        }
    }
    auto Type = pCreateInfo->viewType;
    if (Range.baseMipLevel >= Image->Levels)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    bool Sliced = Image->Volume && Image->SliceViews &&
        (Type == VK_IMAGE_VIEW_TYPE_2D || Type == VK_IMAGE_VIEW_TYPE_2D_ARRAY);
    auto Available = Sliced ? Image->Planes(Range.baseMipLevel) : Image->Layers;
    auto Layers = Range.layerCount == VK_REMAINING_ARRAY_LAYERS ?
        Available - Range.baseArrayLayer : Range.layerCount;
    bool CubeArray = Type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY &&
        device->CubeArrays;
    bool Cube = Type == VK_IMAGE_VIEW_TYPE_CUBE || CubeArray;
    bool Array = Type == (Image->SingleRow ? VK_IMAGE_VIEW_TYPE_1D_ARRAY :
        VK_IMAGE_VIEW_TYPE_2D_ARRAY) && (!Image->Volume || Sliced);
    auto Single = Sliced ? VK_IMAGE_VIEW_TYPE_2D :
        Image->Volume ? VK_IMAGE_VIEW_TYPE_3D : Image->SingleRow ?
        VK_IMAGE_VIEW_TYPE_1D : VK_IMAGE_VIEW_TYPE_2D;
    auto Format = pCreateInfo->format;
    auto const& Formats = Image->Options.Formats;
    if (Formats.Count && !Formats.Contains(Format))
    {
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    }
    auto Inherited = Image->UsageFor(Range.aspectMask);
    auto Usage = Inherited;
    auto Next = static_cast<VkBaseInStructure const*>(pCreateInfo->pNext);
    for (; Next; Next = Next->pNext)
    {
        if (Next->sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO)
        {
            Usage = reinterpret_cast<VkImageViewUsageCreateInfo const*>(
                Next)->usage;
            if (!Usage || (Usage & ~Inherited))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
        }
    }
    // Extended usage applies to the image, not to each individual view.
    // Transfers use the image directly, not the descriptor or framebuffer.
    auto Tiling = Image->Linear ? VK_IMAGE_TILING_LINEAR :
        VK_IMAGE_TILING_OPTIMAL;
    constexpr VkImageUsageFlags ViewUses = VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    auto Supported = Yukari::FormatUsage(
        device->PhysicalDevice,
        Format,
        Tiling);
    if (Usage & ViewUses & ~Supported)
    {
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    }
    bool Stencil = Range.aspectMask == VK_IMAGE_ASPECT_STENCIL_BIT;
    bool Aspect = Image->Depth() && Format == Image->Format &&
        (Stencil || Image->Samples == VK_SAMPLE_COUNT_4_BIT) &&
        (Usage & (VK_IMAGE_USAGE_SAMPLED_BIT |
            VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT));
    bool Alias = Format != Image->Format;
    bool BlockAlias = Alias && (Yukari::Etc(Format) ||
        Yukari::Etc(Image->Format));
    if (BlockAlias && (!Yukari::Etc(Format) || !Yukari::Etc(Image->Format) ||
        Yukari::EtcKind(Format) / 2 != Yukari::EtcKind(Image->Format) / 2))
    {
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    }
    if (Image->Device != device || !Image->Texture || pCreateInfo->flags ||
        (Alias && (!Image->Mutable || Image->Depth() ||
            Yukari::IsDepthFormat(Format) || Yukari::NativeFormat(Format) ==
                DXGI_FORMAT_UNKNOWN)) ||
        (Cube ? (!Image->Cube || Layers % 6 || (!CubeArray && Layers != 6)) :
            (!Array && (Type != Single || Layers != 1))) ||
        (Sliced && (Alias || (Range.levelCount != 1 &&
            (Range.levelCount != VK_REMAINING_MIP_LEVELS ||
                Range.baseMipLevel + 1 != Image->Levels)))) ||
        Range.baseArrayLayer >= Available ||
        (Range.levelCount != VK_REMAINING_MIP_LEVELS &&
            Range.levelCount > Image->Levels - Range.baseMipLevel) ||
        !Range.levelCount || !Layers ||
        Layers > Available - Range.baseArrayLayer)
    {
        Yukari::Trace("Unsupported image view format=%u type=%u levels=%u "
            "layers=%u", pCreateInfo->format, pCreateInfo->viewType,
            Range.levelCount, Range.layerCount);
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    auto Extra = Alias || Aspect ? Layers * sizeof(VkImage_T) : 0;
    auto View = Yukari::Allocate<VkImageView_T, VkImage_T>(
        pAllocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT,
        Extra);
    if (!View)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    View->Channels = Packed;
    View->Aspects = Range.aspectMask;
    View->Usage = Usage;
    View->Image = Sliced ? Image : Image->Layer(Range.baseArrayLayer);
    View->FirstLayer = Range.baseArrayLayer;
    View->Layers = Layers;
    View->Type = Type;
    View->Base = Range.baseMipLevel;
    View->Count = Range.levelCount == VK_REMAINING_MIP_LEVELS ?
        Image->Levels - View->Base : Range.levelCount;
    if (Alias || Aspect)
    {
        View->Original = View->Image;
        auto Storage = Yukari::GetTail<VkImage_T>(View);
        View->Image = ::new (Storage) VkImage_T[Layers];
        VkResult Status = VK_SUCCESS;
        for (uint32_t I = 0; I < Layers; ++I)
        {
            auto& Peer = *View->Image->Layer(I);
            Peer = *View->Original->Layer(I);
            Peer.Texture.Reset();
            Peer.Target.Reset();
            for (auto& Block : Peer.Blocks)
            {
                Block.Reset();
            }
            Peer.Usage = Usage;
            Peer.Format = !Aspect ? Format : Stencil ? VK_FORMAT_R32_UINT :
                VK_FORMAT_R32_SFLOAT;
            Peer.Layers = Layers - I;
            if (!Aspect && Peer.Bytes() != Image->Bytes())
            {
                Status = VK_ERROR_FORMAT_NOT_SUPPORTED;
                break;
            }
            Status = ::CreateBacking(Peer);
            if (Status != VK_SUCCESS)
            {
                break;
            }
        }
        if (Status != VK_SUCCESS)
        {
            ::vkDestroyImageView(device, Yukari::ToHandle<VkImageView>(View),
                pAllocator);
            return Status;
        }
        Yukari::Trace("Typed view format=%u to=%u layers=%u", Image->Format,
            View->Image->Format, Layers);
    }
    if (!Sliced && (Usage & (VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT)))
    {
        VkResult Result = Image->Volume ? Yukari::SampleVolume(*View) :
            Yukari::CreateSampleView(*View);
        if (Result != VK_SUCCESS)
        {
            ::vkDestroyImageView(device, Yukari::ToHandle<VkImageView>(View),
                pAllocator);
            return Result;
        }
    }
    *pView = Yukari::ToHandle<VkImageView>(View);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyImageView(
    VkDevice device,
    VkImageView imageView,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    auto View = Yukari::FromHandle<VkImageView_T>(imageView);
    if (View && View->Original)
    {
        for (uint32_t I = 0; I < View->Layers; ++I)
        {
            View->Image->Layer(I)->~VkImage_T();
        }
    }
    Yukari::Free(View, pAllocator);
}
