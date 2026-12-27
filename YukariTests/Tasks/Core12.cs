// SPDX-License-Identifier: MIT

using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.RegularExpressions;
using static Yukari.Tests.Files;

namespace Yukari.Tests
{
    internal sealed partial class Evidence
    {
        private void CheckFeatureRejections()
        {
            // DeviceFeatures chains the two aggregates instead of their
            // individual structures on Vulkan 1.2. The old registrations
            // still query a fresh instance, but only the aggregate cases
            // find the requested structure and call checkFeatures.
            bool Core11 = Leaf switch
            {
                "16_bit_storage_features" or "multiview_features" or
                "protected_memory_features" or "variable_pointers_features" or
                "sampler_ycbcr_conversion_features" or
                "shader_draw_parameters_features" or
                "vulkan11_features" => true,
                _ => false
            };
            if (!Core11 && Leaf != "host_query_reset_features" &&
                Leaf != "vulkan12_features")
            {
                return;
            }
            var Instances = All(@"vkCreateInstance api=1\.2 ");
            var Reads = All("vkGetPhysicalDeviceFeatures2 core" + End);
            var Pairs = All(@"Vulkan 1\.1 features multiview=1" + Next +
                Prefix + Core12Features + End);
            Check(Node["Result"].InnerText == "Pass" && Instances.Count >= 2 &&
                Reads.Count >= 2 && Pairs.Count >= 2,
                "Missing aggregate feature queries or original result.");
            int Instance = Instances[Instances.Count - 1].Index;
            int Read = Reads[Reads.Count - 1].Index;
            int Pair = Pairs[Pairs.Count - 1].Index;
            Check(Pairs[0].Index < Instance && Instance < Read && Read < Pair,
                "Missing aggregate feature query on the custom instance.");
            const string Rejected = "Unsupported feature structure ";
            string Aggregate = Core11 ? "vulkan11_features" :
                "vulkan12_features";
            if (Leaf != Aggregate)
            {
                const string Group = "dEQP-VK.api.device_init." +
                    "create_device_unsupported_features.";
                Check(Test.Profile.Cases.Contains(Group + Aggregate) &&
                    !Has(Rejected), "Missing aggregate feature case or " +
                        "unexpected individual rejection.");
                return;
            }
            // The pinned factory requests each unsupported field in order.
            // Multiview shaders and variable pointers also set a prerequisite.
            var Expected = new List<string>();
            int Type = Core11 ? 49 : 51;
            int Fields = Core11 ? 12 : 47;
            for (int I = 0; I < Fields; ++I)
            {
                if (Core11 ? I == 4 : I < 2 || (I >= 32 && I <= 37) || I == 46)
                {
                    continue;
                }
                ulong Mask = 1UL << I;
                if (Core11 && (I == 5 || I == 6))
                {
                    Mask |= 1UL << 4;
                }
                if (Core11 && I == 8)
                {
                    Mask |= 1UL << 7;
                }
                Expected.Add(Rejected + $"{Type} mask=0x{Mask:X}");
            }
            Check(Find(Rejected).Index > Pair &&
                Sequence(Rejected, Expected),
                "Missing feature rejection or unexpected requested fields.");
        }

        private void CheckCore12()
        {
            string Result = Node["Result"].InnerText;
            if (Starts("api.info.vulkan1p2."))
            {
                const string Query = "Querying Vulkan 1.2 device ";
                string Expected = Leaf switch
                {
                    "features" => Query + "features succeeded",
                    "properties" => Query + "properties succeeded",
                    "feature_bits_influence" => "pass",
                    "feature_extensions_consistency" =>
                        "Vulkan 1.2 device features are consistent " +
                        "with extensions",
                    "property_extensions_consistency" =>
                        "Vulkan 1.2 device properties are consistent " +
                        "with extension properties",
                    _ => throw new InvalidOperationException(
                        "Unreviewed Vulkan 1.2 query.")
                };
                Check(Result == Expected &&
                    (Leaf != "feature_bits_influence" ||
                        Count("vkCreateDevice queues=") >= 8) &&
                    (Leaf != "features" ||
                        Count(@"Vulkan 1\.2 features ") >= 3) &&
                    (Leaf != "properties" || Count("Timeline difference=" +
                        ulong.MaxValue + End) >= 3),
                    "Missing core feature enable or aggregate query.");
            }
            if (Name == "dEQP-VK.api.info.vulkan1p2_limits_validation.general")
            {
                Check(Result == "pass" &&
                    Line("Timeline difference=" + ulong.MaxValue) &&
                    Line("Maintenance3 descriptors=1024 " +
                        "allocation=2147483648"),
                    "Missing promoted limits.");
            }
            if (Starts("api.info.get_physical_device_properties2.features."))
            {
                switch (Leaf)
                {
                case "imageless_framebuffer_features":
                    CheckSupportedFeature(
                        "VkPhysicalDeviceImagelessFramebufferFeatures",
                        "imagelessFramebuffer",
                        1000108000);
                    break;
                case "uniform_buffer_standard_layout_features":
                    CheckSupportedFeature(
                        "VkPhysicalDeviceUniformBufferStandardLayoutFeatures",
                        "uniformBufferStandardLayout",
                        1000253000);
                    break;
                case "separate_depth_stencil_layouts_features":
                    CheckSupportedFeature(
                        "VkPhysicalDeviceSeparateDepthStencilLayoutsFeatures",
                        "separateDepthStencilLayouts",
                        1000241000);
                    break;
                }
            }
            if (Starts("ubo.") && Name.Contains(".std430"))
            {
                Check(Result == "Full white image ok" && Uniforms > 0 &&
                    VertexShaders > 0 && PixelShaders > 0 &&
                    Line(Api + " draw vertices=6 instances=1 depth=0 " +
                        "indexed=1 discard=0") && ColorImage(100, 100) &&
                    Line("Image to buffer format=37 aspect=1 mip=0 " +
                        "size=100x100 pitch=400") && Completions >= 2,
                    "Missing standard uniform block draw or white image.");
            }
            if (Starts("api.image_clearing.") &&
                Leaf.Contains("_separate_layouts_"))
            {
                bool Depth = Leaf.Contains("_layouts_depth");
                bool Image = Name.Contains(".clear_depth_stencil_image.");
                int Aspect = Depth ? 2 : 4;
                int Other = Depth ? 4 : 2;
                int Layout = Image ? 7 : Depth ? 1000241000 : 1000241002;
                string Clear = Image ? "cmdClearDepthStencilImage" :
                    "cmdClearAttachments";
                Check(Result == Clear + " passed" &&
                    (Image || Line("Render pass version=2 " +
                        "subpasses=1 views=0x0")) &&
                    Has("Clear format=130 mip=0 slice=4294967295 " +
                        $"aspect={Aspect} rect=") &&
                    Line($"Depth stencil layout aspect={Aspect} mip=0 " +
                        $"old={Layout} new=1") &&
                    Has($"Image to buffer format=130 aspect={Aspect} ") &&
                    !Has($"Image to buffer format=130 aspect={Other} ") &&
                    Completions > 0,
                    "Missing selected aspect clear or readback.");
            }
            if (Starts("api.copy_and_blit.") &&
                Name.Contains("_separate_layouts."))
            {
                bool Blit = Name.Contains(".blit_image.");
                Check(Result == (Blit ? "Pass" : "CopiesAndBlitting test") &&
                    Has("Depth stencil layout aspect=2 mip=0 old=0 new=") &&
                    Has("Depth stencil layout aspect=4 mip=0 old=0 new=") &&
                    (Blit || Count("Depth copy format=130 ") >= 2) &&
                    Has("Image to buffer format=130 aspect=2 ") &&
                    Has("Image to buffer format=130 aspect=4 ") &&
                    Completions >= 2,
                    "Missing separate depth and stencil transfers.");
            }
            if (Starts("imageless_framebuffer.none."))
            {
                bool Input = Leaf == "multisubpass";
                int Bindings = Leaf == "different_attachments" ? 2 : 1;
                int Images = Leaf == "color" ? 1 : 2;
                int Attachments = Input ? 2 : 1;
                Check(Result == "Pass" &&
                    Count($"Imageless bind attachments={Attachments} " +
                        "layers=1" + End) == Bindings &&
                    (!Input || (Has("Next subpass index=1 ") &&
                        Has("Subpass input index=0 "))) &&
                    VertexShaders > 0 && PixelShaders > 0 &&
                    Draws == Images && Completions >= Images &&
                    Count("Image to buffer format=37 aspect=1 mip=0 " +
                        "size=32x32 pitch=128" + End) == Images,
                    "Missing imageless attachments, draws or readback.");
            }
            if (Starts("renderpasses.renderpass2.depth_stencil_resolve.misc."))
            {
                Check(Result == "Pass" &&
                    Line("Depth stencil resolve depth=1 stencil=1 none=1"),
                    "Missing sample zero resolve modes.");
                if (Leaf == "resolve_stencil_aspect_that_is_not_present")
                {
                    // The factory requests both modes for D16, writes the
                    // multisample depth once and resolves it again on LOAD.
                    Check(Count("Render pass version=2 subpasses=1 views=0x0" +
                        End) == 2 && DepthDraws >= 2 &&
                        Count("Depth stencil sample=0 aspect=2 size=16x16" +
                            End) == 2 &&
                        !Has("Depth stencil sample=0 aspect=4") &&
                        Count("Image to buffer format=124 aspect=2 mip=0 " +
                            "size=16x16 pitch=32" + End) == 2 &&
                        Completions > 2,
                        "Missing repeated D16 sample zero resolves.");
                }
            }
            if (Starts("multiview.") && Name.Contains(".view_mask_iteration."))
            {
                CheckViewMasks(Result);
            }
        }

        private void CheckViewMasks(string Result)
        {
            bool General = Leaf.EndsWith("_general_layout",
                StringComparison.Ordinal);
            string List = Leaf.Replace("_general_layout", "");
            var (Size, Layers) = List switch
            {
                "15" => (16, 4),
                "8" => (64, 8),
                "1_2_4_8" => (128, 4),
                "15_15_15_15" => (32, 5),
                "8_1_1_8" => (64, 6),
                "5_10_5_10" => (32, 4),
                "1_2_4_8_16_32" => (16, 10),
                _ => throw new InvalidOperationException("Unknown view masks.")
            };
            int Version = Starts("multiview.renderpass2.") ? 2 : 1;
            var Masks = List.Split('_').Select(int.Parse).ToArray();
            var Passes = All("Render pass version=");
            var Modules = All(@"SPIR-V module version=(\w+) bytes=[1-9]\d*" +
                End);
            Check(Result == "Pass" && Passes.Count == Masks.Length &&
                Modules.Count == 2 && Modules[1].Index < Passes[0].Index &&
                Modules[0].Groups[1].Value == "0x00010500" &&
                Modules[1].Groups[1].Value == "0x00010000",
                "Missing SPIR-V 1.5 vertex program or mask iterations.");
            for (int I = 0; I < Masks.Length; ++I)
            {
                int Start = Passes[I].Index;
                int Stop = I + 1 < Masks.Length ? Passes[I + 1].Index :
                    Text.Length;
                string Trace = Text.Substring(Start, Stop - Start);
                int Mask = Masks[I];
                int Width = 0;
                for (int Bits = Mask; Bits != 0; Bits >>= 1)
                {
                    ++Width;
                }
                // The default CTS device opens one queue. Its first image
                // clear separates pipeline creation from internal shaders.
                string Clear = "Clear format=41 mip=0 slice=4294967295 " +
                    $"aspect=1 rect=0,0,{Size}x{Size} draw=1";
                int FirstClear = Trace.IndexOf(Clear, StringComparison.Ordinal);
                string[] Stages =
                {
                    $"Graphics profile=ps_{Model} verified bindings=1",
                    $"Graphics profile=vs_{Model} verified bindings=1"
                };
                Check(FirstClear > 0 && Sequence("Graphics profile=", Stages,
                    Trace.Substring(0, FirstClear)),
                    "Missing view mask shader bindings.");
                var Expected = new List<string>
                {
                    $"Render pass version={Version} subpasses=1 " +
                        $"views=0x{Mask:X}",
                    $"Framebuffer format=41 mip=0 size={Size}x{Size}",
                    $"Frame extent={Size}x{Size} first=0 layers={Width} " +
                        "volume=0",
                    "View index stage=16"
                };
                if ((Mask & 1) != 0)
                {
                    Expected.Add("Attachment first use index=0 format=41 " +
                        $"samples=1 layout={(General ? 1 : 2)} load=1 " +
                        "store=0 stencil=2,1");
                }
                int Active = Enumerable.Range(0, Width).Count(View =>
                    (Mask & (1 << View)) != 0);
                string Draw = Api + " draw vertices=3 " + Normal;
                // The image clear covers every layer. The attachment load
                // clear and the fragment draw cover just the current mask.
                for (int N = 0; N < Layers + Active; ++N)
                {
                    Expected.Add(Clear);
                    Expected.Add("Integer clear format=41 level=0 " +
                        "bits=00000000");
                    Expected.Add(Draw);
                }
                for (int View = 0; View < Width; ++View)
                {
                    if ((Mask & (1 << View)) != 0)
                    {
                        Expected.Add($"Multiview subpass=0 view={View}");
                        Expected.Add("SM4 point states t60 mask=0x0");
                        Expected.Add("Vertex base=0 instance=0 indexed=0");
                        Expected.Add(Draw);
                    }
                }
                for (int N = 0; N < Layers; ++N)
                {
                    Expected.Add($"{Api} image read format=41 width={Size} " +
                        $"height={Size} pitch={Size * 4}");
                    Expected.Add("Image to buffer format=41 aspect=1 mip=0 " +
                        $"size={Size}x{Size} pitch={Size * 4}");
                }
                string Work = "Render pass version=|Framebuffer format=|" +
                    "Frame extent=|View index stage=|Attachment first use |" +
                    "Clear format=|Integer clear |Multiview subpass=|" +
                    "SM4 point states |" +
                    "Vertex base=|Image to buffer |" + Api +
                    " (draw |image read )";
                string Read = Prefix + Api + " image read format=41 .*" +
                    Next + Prefix + Event + Next + Prefix + "Image to buffer ";
                Check(Sequence(Work, Expected, Trace) &&
                    Regex.Matches(Trace, Read).Count == Layers &&
                    Regex.IsMatch(Trace, Prefix + Draw + Next + Prefix +
                        Event + Next + Prefix + Api + " image read "),
                    "Missing active views, clears or completed readback.");
            }
        }
    }
}
