// SPDX-License-Identifier: MIT

using System;
using System.Linq;
using System.Text.RegularExpressions;
using static Yukari.Tests.Files;

namespace Yukari.Tests
{
    internal sealed partial class Evidence
    {
        private void CheckFeatureChain()
        {
            bool Query = Starts("api.info.get_physical_device_properties2." +
                "features.");
            if (!Query && !Starts("api.device_init." +
                "create_device_unsupported_features."))
            {
                return;
            }
            var (Type, Fields) = Leaf switch
            {
                "16_bit_storage_features" => (1000083000, new[] {
                    "storageBuffer16BitAccess",
                    "uniformAndStorageBuffer16BitAccess",
                    "storagePushConstant16", "storageInputOutput16" }),
                "protected_memory_features" => (1000145001,
                    new[] { "protectedMemory" }),
                "sampler_ycbcr_conversion_features" => (1000156004,
                    new[] { "samplerYcbcrConversion" }),
                "shader_draw_parameters_features" => (1000063000,
                    new[] { "shaderDrawParameters" }),
                "variable_pointers_features" => (1000120000,
                    new[] { "variablePointersStorageBuffer",
                        "variablePointers" }),
                _ => (0, Array.Empty<string>())
            };
            if (Type == 0)
            {
                return;
            }
            if (Query)
            {
                // The factory also returns Pass when it skips both queries.
                Check(Node["Result"].InnerText == "Querying succeeded" &&
                    Count("Single feature query type=" + Type + End) == 2 &&
                    Fields.All(Field => Regex.IsMatch(Node.InnerText,
                        @"(?m)^[ \t]*" + Field + " = 0" + End)),
                    "Missing promoted feature values or repeated query.");
            }
            else
            {
                Check(Count("Unsupported feature structure " + Type + End) ==
                    Fields.Length, "Missing individual feature rejections.");
            }
        }

        private void CheckCore11()
        {
            CheckFeatureChain();
            if (Starts("api.maintenance3_check.") ||
                (Starts("api.info.vulkan1p2_limits_validation.") &&
                    Leaf == "khr_maintenance_3"))
            {
                Check(Line("Maintenance3 descriptors=1024 " +
                    "allocation=2147483648"),
                    "Missing maintenance3 limits.");
                if (Leaf == "descriptor_set")
                {
                    // Each nonempty subset of the eleven core descriptor types.
                    Check(Count(@"Descriptor support bindings=[1-9]\d* " +
                        "supported=1" + End) == (1 << 11) - 1,
                        "Missing layout combinations.");
                }
            }
            if (Starts("api.command_buffers.trim_command_pool"))
            {
                bool Secondary = Leaf.EndsWith("_secondary");
                var Parts = Regex.Split(Text, Prefix +
                    "vkTrimCommandPool" + End);
                Check(Parts.Length == 301, "Incomplete pool trimming.");
                for (int I = 0; I < Parts.Length; ++I)
                {
                    // Ten events after each trim, plus a peak of one hundred
                    // immediately before every tenth trim, starting at zero.
                    int Events = (I > 0 ? 10 : 0) +
                        (I < 300 && I % 10 == 0 ? 100 : 0);
                    Check(Regex.Matches(Parts[I], Prefix + "Event set=1" + End)
                        .Count == Events && Regex.Matches(Parts[I], Prefix +
                        "Execute secondary pass=0 ").Count ==
                            (Secondary ? Events : 0),
                        "Missing submitted events around pool trim " + I);
                }
            }
            if (Name == "dEQP-VK.api.descriptor_pool.out_of_pool_memory")
            {
                Check(Node["Result"].InnerText == "Pass" &&
                    Count("Descriptor pool exhausted requested=3 capacity=2 " +
                        "rolledBack=2" + End) == 11,
                    "Missing set exhaustion and rollback.");
            }
            if (Name == "dEQP-VK.api.external.misc.zero_handle_memory")
            {
                Check(Line("Memory export handleTypes=0") &&
                    Count("Map offset=0 end=1024" + End) == 2 &&
                    Has("Free allocation bytes=1024 "),
                    "Missing zero-handle allocation and host round trip.");
            }
            if (Starts("api.buffer_memory_requirements.") &&
                Name.Contains(".method2."))
            {
                Check(Line("vkGetBufferMemoryRequirements2"),
                    "Missing buffer requirements2.");
            }
            if (Starts("memory.requirements.extended.") ||
                Starts("memory.requirements.dedicated_allocation."))
            {
                var Kind = Name.Contains(".buffer.") ? "Buffer" : "Image";
                int Calls = Count("vkGet" + Kind + "MemoryRequirements2" + End);
                Check(Calls > 0 &&
                    !Node.InnerText.Contains("nothing to check") &&
                    (!Name.Contains(".dedicated_allocation.") ||
                    Count(@"Dedicated requirements bytes=[1-9]\d* " +
                        "types=0x[1-9A-F] prefers=0 requires=0" + End) == Calls),
                    "Missing extended memory requirements or dedicated chain.");
            }
            if (Starts("memory.binding."))
            {
                bool Alias = Name.Contains(".aliasing.");
                bool Image = Leaf.StartsWith("image_");
                var Kind = Image ? "Image" : "Buffer";
                Check(Count("vkBind" + Kind + "Memory2 count=10" + End) ==
                    (Alias ? 2 : 1) && Count("Map offset=") >= 11 &&
                    (Image ? ImageUploads >= 10 && ImageReads >= 10 &&
                        (!Alias || Count("Image alias shared offset=") == 10) :
                        Count("Transfer Copy source=") == 20) &&
                    Completions >= 10,
                    "Missing bulk bindings, transfers or host checks.");
            }
            CheckDedicated();
            if (Starts("renderpasses.") &&
                Name.Contains(".formats.") &&
                (Leaf.Contains("_use_input_aspect") ||
                    Leaf.EndsWith("_depth_read_only") ||
                    Leaf.EndsWith("_stencil_read_only")))
            {
                CheckPassFormats();
            }
            CheckViewport();
            CheckSlices();
            CheckTemplate();
            if (Starts("ssbo.layout.") &&
                Is(@"\.(relaxed_block\w*|relaxed\.\d+)$"))
            {
                Check(StorageShaders > 0 && Calls > 0 && StorageReads > 0 &&
                    Completions >= StorageReads && Line(Submit + 1) &&
                    Line(Work + @"1,1,1 passes=[1-9]\d* batch=\d+") &&
                    Has(@"Compute output set=\d+ binding=\d+ bytes=[1-9]"),
                    "Missing relaxed block execution or storage output.");
                CheckBatches();
            }
        }

        private void CheckDedicated()
        {
            if (Starts("api.copy_and_blit.") &&
                Is(@"\.(core|dedicated_allocation)\.image_to_buffer" +
                    @"(_general_layout)?\.2d_images\.mip_copies_"))
            {
                CheckCompressedCopies();
                return;
            }
            if (Starts("renderpasses.") &&
                Is(@"\.renderpass[12]\.dedicated_allocation\.simple\." +
                    "no_attachments$"))
            {
                // With no attachments the only dedicated resource is the
                // vertex buffer for the inline quad (six two-float vertices).
                int Version = Starts("renderpasses.renderpass2.") ? 2 : 1;
                string[] Expected =
                {
                    $"Render pass version={Version} subpasses=1 views=0x0",
                    "Framebuffer attachments=0 size=64x64 layers=1",
                    "Dedicated buffer allocation bytes=48 type=1",
                    "Map offset=0 end=48",
                    "Dedicated buffer bound bytes=48",
                    "Bind offset=0 bytes=48",
                    Api + " draw vertices=6 " + Normal,
                    Event
                };
                Check(Node["Result"].InnerText == "Pass" &&
                    Messages.Contains("Subpass uses inlined commands") &&
                    Messages.Any(Item => Item.StartsWith(
                        "Rendering grid quad to ", StringComparison.Ordinal)) &&
                    Sequence("Render pass version=|Framebuffer |Dedicated " +
                        "(?:buffer|image) |Map offset=|Bind offset=|" +
                        Api + "( draw | image |_QUERY_EVENT )", Expected),
                    "Missing attachmentless pass or dedicated vertex draw.");
                return;
            }
            bool Mapping = Starts("memory.mapping.dedicated_alloc.");
            bool Bulk = Starts("memory.binding.regular.dedicated.") ||
                Starts("memory.binding.regular.overallocated.");
            if (!Bulk && !Mapping && !Starts("api.buffer.dedicated_alloc.") &&
                !Starts("api.buffer_view.create.dedicated_alloc.") &&
                !Starts("api.fill_and_update_buffer.dedicated_alloc.") &&
                (!Name.Contains(".dedicated_allocation.") ||
                    Starts("memory.requirements.")))
            {
                return;
            }
            bool Buffer = Bulk ? Leaf.StartsWith("buffer_") :
                Mapping ? Name.Contains(".buffer.") : Starts("api.buffer") ||
                Starts("api.fill_and_update_buffer.") ||
                Name.Contains(".buffer_to_buffer.");
            string Kind = Buffer ? "buffer" : "image";
            var Allocations = All("Dedicated " + Kind +
                @" allocation bytes=[1-9]\d* type=\d+" + End);
            if (Mapping)
            {
                Check(Allocations.Count == (Leaf == "implicit_unmap" ? 128 : 1)
                    && Line("vkGet" + (Buffer ? "Buffer" : "Image") +
                        "MemoryRequirements2") &&
                    Has("Dedicated requirements ") && Has("Map offset="),
                    "Missing dedicated mapping or query.");
                return;
            }
            var Bindings = All("Dedicated " + Kind +
                @" bound bytes=[1-9]\d*" + End);
            Check(Allocations.Count >= (Bulk ? 10 : 1) &&
                Bindings.Count == Allocations.Count &&
                Enumerable.Range(0, Bindings.Count).All(I =>
                    Allocations[I].Index < Bindings[I].Index),
                "Missing dedicated allocation or binding.");
            if (Starts("renderpasses."))
            {
                Check(Has("Framebuffer format=") &&
                    (!Starts("renderpasses.renderpass2.") ||
                        Has("Render pass version=2 ")),
                    "Missing dedicated attachments or render pass version.");
            }
            if (Starts("api.image_clearing.") ||
                (Starts("api.copy_and_blit.") && !Buffer) ||
                Starts("pipeline.monolithic.image."))
            {
                Check(ImageReads > 0 && Completions > 0,
                    "Missing dedicated image result.");
            }
        }

        private void CheckViewport()
        {
            if (!Starts("draw.renderpass.") ||
                !Is(@"\.((negative|zero)_viewport_height|offscreen_viewport)\."))
            {
                return;
            }
            bool Static = Name.Contains(".offscreen_viewport.");
            bool Discard = Leaf.EndsWith("_cull_both");
            if (!Static)
            {
                // Both factories in vulkan-cts-1.4.7.2 pass false for
                // zeroViewportHeight. Verify the reference branch as well
                // as the dynamic viewport, not the registration label.
                var Branches = Messages.Where(Item => Item.StartsWith(
                    "Drawing two triangles with ", StringComparison.Ordinal))
                    .ToArray();
                var Draw = Find(Api + " draw vertices=6 ");
                var Height = Find("Viewport height=-128 dynamic=1" + End);
                var Read = Find(Api + " image read format=37 width=256 " +
                    "height=128 pitch=1024" + Next + Prefix + Event + End);
                Check(Branches.Length == 1 && Branches[0].StartsWith(
                    "Drawing two triangles with negative viewport height,",
                    StringComparison.Ordinal) && Draw.Success && Read.Success &&
                    Draw.Index < Read.Index &&
                    Count("Viewport height=") == (Discard ? 0 : 1) &&
                    (Discard || (Height.Success && Height.Index < Draw.Index)),
                    "Missing negative viewport reference or dynamic height.");
            }
            else if (Leaf.EndsWith("_negative_height"))
            {
                Check(Line(@"Viewport height=-[1-9]\d* dynamic=0"),
                    "Missing negative offscreen viewport height.");
            }
            Check(Draws == 1 && Line(Api + " draw vertices=" + (Static ? 4 : 6) +
                " instances=1 depth=0 indexed=0 discard=" + (Discard ? 1 : 0)) &&
                ImageReads > 0 && Completions > 0,
                "Missing viewport transform, rasterization or result.");
        }

        private void CheckSlices()
        {
            if (!Starts("api.copy_and_blit.") ||
                !Is(@"\.image_to_image\.3d_images\.[23]d_to_[23]d_"))
            {
                return;
            }
            int From = Leaf.StartsWith("3d_to_") ? 1 : 0;
            Check(Count("Slice copy ") == 16 && ImageReads >= 16 &&
                ImageUploads >= 16 && Completions > 0,
                "Missing volume or array transfers.");
            for (int Z = 0; Z < 16; ++Z)
            {
                int Size = Leaf.EndsWith("_regions") ? 32 - Z : 32;
                Check(Line($"Slice copy from3D={From} z={Z} mip=0,0 " +
                    $"size={Size}x{Size}"), "Incorrect layer or slice extent.");
            }
        }

        private void CheckTemplate()
        {
            if (!Starts("binding_model.shader_access.") ||
                !Name.Contains(".bind.with_template."))
            {
                return;
            }
            var Updates = All("vkUpdateDescriptorSetWithTemplate " +
                @"entries=([1-9]\d*)" + End);
            bool Compute = Name.Contains(".compute.");
            var Execution = Find(Compute ? Work : Api + " draw vertices=24 ");
            Check(Updates.Count > 0 && Execution.Success,
                "Missing template update or consumer.");
            foreach (Match Update in Updates)
            {
                var Creation = Find("Descriptor template created entries=" +
                    Update.Groups[1].Value + End);
                Check(Creation.Success && Creation.Index < Update.Index &&
                    Update.Index < Execution.Index,
                    "Template creation, update and consumer out of order.");
            }
            if (Compute)
            {
                Check(StorageShaders > 0 && Calls > 0 && StorageReads > 0 &&
                    Completions >= StorageReads && Has(Submit),
                    "Missing template dispatch or output.");
            }
            else
            {
                Check((!Name.Contains(".secondary_cmd_buf.") ||
                    Has("Execute secondary pass=1 ")) &&
                    Line(Api + " draw vertices=24 " + Normal) &&
                    ColorImage(128, 128) && Completions > 0,
                    "Missing template selection, drawing or result.");
            }
        }
    }
}
