// SPDX-License-Identifier: MIT

using System;
using System.Linq;
using System.Text.RegularExpressions;
using static Yukari.Tests.Files;

namespace Yukari.Tests
{
    internal sealed partial class Evidence
    {
        private const string Pipeline = @"^dEQP-VK\.pipeline\.monolithic\.";
        private const string Assembly = Pipeline +
            @"input_assembly\.primitive_" +
            @"(restart|topology)\.index_type_uint(16|32)\." +
            "(no_restart_|restart_all_|restart_disabled_)?triangle_";
        private const string Normal = "instances=1 depth=0 indexed=0 discard=0";
        private int DepthDraws => Count(Api +
            @" draw vertices=\d+ instances=\d+ depth=1");
        private bool ColorImage(int Width, int Height, int Format = 37,
            int Unit = 4)
        {
            return Line($"{Api} image read format={Format} width={Width} " +
                $"height={Height} pitch={Width * Unit}");
        }

        private void CheckBindPoints()
        {
            // The strip produces two native triangles. Each has its own
            // fragment scatter, separate from the one application dispatch.
            var Published = All("Fragment store published size=1x1 words=1" +
                End);
            var Work = Find("Compute work groups=1,1,1 passes=1 batch=0" + End);
            Check(Published.Count == 2 && Work.Success &&
                (Leaf == "cmd_draw_dispatch" ? Published[1].Index < Work.Index :
                    Leaf == "cmd_dispatch_draw" && Work.Index <
                        Published[0].Index) &&
                Line("Fragment store target=1 set=0 slot=0 element=0") &&
                Line($"DXBC {Profile} texture=t24 dimension=4") &&
                Line("Assemble list kind=1 count=4 indexed=0 " +
                    "restart=0 unit=0") &&
                Line(Api + " list stream count=2 width=3") &&
                Count(Api + " color slots=2" + End) == 2 &&
                Count(Api + " draw vertices=3 instances=1 depth=0 " +
                    "indexed=1 discard=0" + End) == 2 &&
                Line("Compute output set=0 binding=0 bytes=4") &&
                Count(Command + " groups=1,1,1 ") == 3 &&
                Count(Readback + "4" + End) == 3 &&
                Line("Compute submit complete dispatches=1") &&
                Completions >= 3 && ColorImage(1, 1),
                "Missing independent graphics and compute buffer writes.");
        }

        private void CheckStageExecution()
        {
            bool Copy = Starts("glsl.logical_copy.") &&
                (Leaf == "initialized_struct" || Leaf == "undefined_memory");
            if (Copy || Name == "dEQP-VK.glsl.crash_test.divbyzero_vert")
            {
                // The undefined-memory case has no value assertion. Require
                // the actual GPU point pass and bounded publication too.
                int Offset = Copy ? 16 : 0;
                int Words = Copy ? 4 : 20;
                Check(Draws >= 2 && VertexShaders > 0 && PixelShaders > 0 &&
                    Line(Api + @" draw vertices=[1-9]\d* instances=" + Words +
                        @" depth=0 indexed=[01] discard=0") &&
                    ColorImage(Words, 1, 98) &&
                    Line($"Vertex store offset={Offset} words={Words} " +
                        $"published={Words * 4}") && Completions >= 2,
                    "Missing vertex storage draw or publication.");
            }
            else if (Starts("rasterization.") && Is(
                @"^dEQP-VK\.rasterization\.(interpolation_multisample_4_bit\." +
                @"(non_strict_)?lines|primitives_multisample_4_bit\." +
                @"no_stipple\.non_strict_lines)$"))
            {
                Check(Line($"Graphics profile=gs_{Model} verified bindings=1") &&
                    Line(@"Line rectangle viewport=\S+x\S+ samples=4") &&
                    Has(Api + " samples=4 mask=") && Draws > 0 &&
                    ImageReads > 0 && Completions > 0,
                    "Missing multisample line geometry or readback.");
            }
            else if (Name ==
                "dEQP-VK.texture.explicit_lod.2d.formats.r32g32_sfloat_linear")
            {
                Check(Has("RG32 float filtering=1 flags=") &&
                    Line(@"Sample slot=\d+ format=103") && Draws > 0 &&
                    ImageReads > 0 && Completions > 0,
                    "Missing RG32 filtering support or sampling draw.");
            }
            else if (Name ==
                "dEQP-VK.glsl.builtin.precision.reflect.highp.vec2")
            {
                Check(Line("SM4 ordered reflection projection") &&
                    StorageShaders > 0 && Calls > 0 && StorageReads == Calls &&
                    Has(Submit) && Completions >= Calls,
                    "Missing reflection dispatches or storage readbacks.");
            }
        }

        private bool CheckViewExecution()
        {
            if (Starts("glsl.builtin_var.simple.fragcoord_") &&
                (Leaf == "fragcoord_w" || Leaf == "fragcoord_xyz"))
            {
                int Required = Leaf == "fragcoord_w" ? 8 : 7;
                var Mask = Find("DXBC ps_" + Model + @" position mask=(\d+)");
                Check(Mask.Success &&
                    (Number(Mask, 1) & Required) == Required && Draws > 0 &&
                    Has(Api + " image read format=91 ") &&
                    Completions > 0,
                    "Missing fragment position or RGBA16 readback.");
            }
            if (Starts("graphicsfuzz.cov-") && Is(
                @"\.(cov-fragcoord-bitwise-and-loop-reduce-value-index-array|" +
                "cov-function-loop-modify-ivec-components-infinite-loop-" +
                "never-executed|cov-two-functions-loops-copy-elements-" +
                "infinite-loops-never-executed)$"))
            {
                Check(Has("SM4 structured fragment edits=") &&
                    Has("DXBC ps_" + Model + @" loops=[1-9]") &&
                    Has("SM4 point states t60 ") && Draws > 0 &&
                    ImageReads > 0 && Completions > 0,
                    "Missing dynamic loop or raster domain binding.");
            }
            bool Position = Starts("pipeline.monolithic.no_position.");
            if (Position)
            {
                Check(Draws > 0 && ImageReads > 0 && Completions > 0,
                    "Missing vertex execution or position test readback.");
            }
            if (!Starts("multiview.") &&
                !(Position && Name.Contains(".multiview.")) &&
                !(Starts("draw.renderpass.") && Name.Contains("_multiview")))
            {
                return false;
            }
            bool Queries = Name.Contains(".non_precise_queries");
            bool Readback = Name.Contains(".readback_");
            bool Depth = Name.Contains(".depth_without_fragment_shader.");
            int Version = Starts("multiview.renderpass2.") ? 2 : 1;
            Check(Line($"Render pass version={Version} " +
                @"subpasses=[1-9]\d* views=0x[1-9A-F][0-9A-F]*") &&
                (Readback || (Draws > 0 &&
                    Line(@"Multiview subpass=\d+ view=[0-5]"))) &&
                Completions > 0 && (Queries ? Has("Query available index=") &&
                    Has(@"Query (get|copy) first=") : ImageReads > 0),
                "Missing multiview render pass, execution or result.");
            if (Name.Contains(".index.vertex_shader.") ||
                Name.Contains(".index.fragment_shader."))
            {
                int Stage = Name.Contains(".vertex_shader.") ? 1 : 16;
                Check(Line("View index stage=" + Stage) &&
                    Has("SM4 point states t60 "), "Missing view index input.");
            }
            if (Depth)
            {
                Check(DepthDraws > 0 && VertexShaders > 0 &&
                    Line("Depth rasterization without pixel shader colors=0"),
                    "Missing multiview depth-only draw.");
            }
            return Depth;
        }

        private void CheckDrawCount()
        {
            if (!Starts("draw.renderpass.indirect_draw.") ||
                !Is(@"\.(indirect_draw_((param_)?count|multiview)|" +
                    @"indexed_draw_count_clamping)"))
            {
                return;
            }
            bool Clamp = Name.Contains(".indexed_draw_count_clamping.");
            bool Indexed = Name.Contains(".indexed");
            bool Empty = Leaf.EndsWith("_count_0");
            bool Parameter = Name.Contains(".indirect_draw_param_count");
            bool Instanced = Name.Contains("_instanced.no_first_instance.");
            int Expected = Clamp ? 4 : Empty ? 0 : 1;
            int Value = Clamp ? 4096 : Parameter && !Instanced ? 3 :
                Empty && !Parameter ? 0 : 1;
            int Maximum = Clamp ? 4 : Parameter ? Expected : 3;
            int Stride = Indexed ? 40 : 32;
            var Reads = All(@"Draw count offset=(\d+) value=(\d+) max=(\d+) " +
                @"stride=(\d+) draws=(\d+) indexed=(\d+)" + End);
            Check(Reads.Count == 2 && Reads.Cast<Match>().All(Item =>
                Number(Item, 1) == (Clamp ? 0 : 12) &&
                Number(Item, 2) == Value && Number(Item, 3) == Maximum &&
                Number(Item, 4) == Stride && Number(Item, 5) == Expected &&
                Number(Item, 6) == (Indexed ? 1 : 0)) &&
                Count("Indirect draw indexed=") == 2 * Expected &&
                (Empty || Draws >= 2 * Expected) && ImageReads > 0 &&
                Completions > 0, "Missing execution-time indirect count.");
            if (Name.Contains("_data_from_compute"))
            {
                var Writes = All(Readback + @"[1-9]\d*" + End);
                Check(Calls >= 2 && Writes.Count >= 2 &&
                    Writes[1].Index < Reads[0].Index &&
                    Line(Readback + "16"),
                    "Missing generation of indirect arguments and count.");
            }
        }

        private void CheckDepthStencilWork()
        {
            bool Transfer = Is(@"^dEQP-VK\.api\.copy_and_blit\." +
                @"(core|dedicated_allocation)\.blit_image\.all_formats\." +
                @"depth_stencil\.2d\.d32_sfloat_s8_uint_");
            if (Transfer)
            {
                Check(Line("Depth stencil blit aspects=2") &&
                    Line("Depth stencil blit aspects=4") && ImageReads >= 2,
                    "Missing independent depth or stencil transfers.");
            }
            if (!Transfer && (!Starts("renderpasses.") ||
                !Name.Contains(".low_resolution_z.")))
            {
                return;
            }
            bool Second = Starts("renderpasses.renderpass2.");
            bool Blit = Transfer || Leaf == "blit_invalidates" ||
                Is(Second ? @"\.fuzz\.(12|14)$" : @"\.fuzz\.[4578]$");
            if (Blit)
            {
                Check(Line("Depth stencil blit aspects=6") &&
                    Line("Stencil bitplanes=8") &&
                    Count("Blit from=130 to=130 filter=0 ") >= 10 &&
                    Blits >= 10 && Completions > 0,
                    "Missing combined depth/stencil blit.");
            }
            if (Leaf == "atomics" || Name.EndsWith(Second ?
                ".fuzz.14" : ".fuzz.15"))
            {
                Check(Line("Fragment counter offset=36 delta=1") &&
                    Line("Fragment counter published offset=36 " +
                        @"covered=[1-9]\d*") &&
                    Line(Readback + "4") && Calls > 0 && DepthDraws > 0 &&
                    Completions > 0, "Missing fragment counter update.");
            }
        }

        private void CheckDedicatedGroup()
        {
            const string Mask = "Allocation device mask=1";
            const string Image =
                "Dedicated image allocation bytes=262144 type=0";
            const string Alias = "Image alias created offset=0 bytes=262144";
            const string Bound = "Dedicated image bound bytes=262144";
            const string Copy = "Transfer Copy source=0 destination=0 bytes=";
            // The tessellation level buffer is allocated and bound, but the
            // triangle path only transfers vertices, indices and color.
            string[] Expected =
            {
                Mask, "Dedicated buffer allocation bytes=48 type=0",
                "Dedicated buffer bound bytes=48",
                Mask, "Dedicated buffer allocation bytes=12 type=0",
                "Dedicated buffer bound bytes=12",
                Mask, "Dedicated buffer allocation bytes=16 type=0",
                "Dedicated buffer bound bytes=16",
                Mask, "Dedicated buffer allocation bytes=16 type=0",
                "Dedicated buffer bound bytes=4",
                Mask, Image, Mask, Image, Alias, Bound, Alias, Bound,
                "vkCmdSetDeviceMask mask=1",
                Copy + 48, Copy + 12, Copy + 16,
                "Uniform slot=0 bytes=16",
                Api + " draw vertices=3 instances=1 depth=0 " +
                    "indexed=1 discard=0",
                Api + " image read format=37 width=256 height=256 pitch=1024"
            };
            Check(Node["Result"].InnerText ==
                "Device group verification passed" &&
                Sequence("Allocation device mask=|Dedicated (buffer|image) |" +
                    "Image alias |vkCmdSetDeviceMask |Transfer Copy |" +
                    "Uniform slot=|" + Api + " (draw |image read )",
                    Expected) &&
                Line(Api + " image read format=37 width=256 height=256 " +
                    "pitch=1024" + Then + Event),
                "Missing dedicated group binding, draw or comparison.");
        }

        private void CheckGraphics()
        {
            CheckDepthStencilWork();
            CheckDrawCount();
            CheckStageExecution();
            bool ViewDepth = CheckViewExecution();
            int Internal = Swizzles + Blits;
            int Discards = Count(Api + " draw vertices=.* discard=1");
            bool Stencil = Starts("pipeline.monolithic.stencil.nocolor." +
                "format.d32_sfloat_s8_uint.states.");
            if (Stencil)
            {
                Check(PixelShaders == 0 && Internal == 0 &&
                    VertexShaders == 4 &&
                    DepthDraws == 16 && Draws == 16 && Completions >= 2 &&
                    ColorImage(32, 32, 130, 1) &&
                    Count("Stencil split triangles=2 instances=1" + End) == 4,
                    "Missing stencil-only face coverage.");
            }
            bool DepthOnly = Is(Pipeline + @"depth\.nocolor\.format\.\w+\." +
                @"(depth_test_disabled\.depth_write_enabled|" +
                @"host_visible\.local_memory_depth_buffer)$");
            if (DepthOnly)
            {
                int Format = Name.Split('.')[6] switch
                {
                    "d16_unorm" => 124,
                    "d32_sfloat" => 126,
                    "d32_sfloat_s8_uint" => 130,
                    _ => throw new InvalidOperationException(
                        "Unexpected depth-only format.")
                };
                int Size = Name.Contains(".host_visible.") ? 256 : 32;
                Check(VertexShaders == 4 && PixelShaders == 0 &&
                    Internal == 0 && Draws == 4 && Completions >= 2 &&
                    Count(Api + " draw vertices=6 instances=1 depth=1 " +
                        "indexed=0 discard=0" + End) == 4 &&
                    ColorImage(Size, Size, Format, Format == 124 ? 2 : 4),
                    "Missing depth-only quads or depth readback.");
            }
            bool NoFragment = Is(Pipeline + @"empty_fs\.(vert|geom)_no_fs$");
            if (NoFragment)
            {
                // Both names register a vertex-only pipeline in this CTS.
                Check(VertexShaders == 1 && PixelShaders == 0 &&
                    Draws == 1 && Internal == 0 && Completions >= 2 &&
                    Line("Depth rasterization without pixel shader colors=1") &&
                    Line(Api + " draw vertices=12 instances=1 depth=1 " +
                        "indexed=0 discard=0") && ColorImage(2, 2, 124, 2),
                    "Missing vertex-only depth rasterization or D16 readback.");
            }
            if (Starts("pipeline.monolithic.bind_point.graphics_compute." +
                "write_write."))
            {
                CheckBindPoints();
            }
            Check(Draws >= Discards && (Draws + Internal == 0 ||
                (VertexShaders > 0 && Completions > 0)) &&
                (Draws + Internal == Discards || PixelShaders > 0 ||
                    Stencil || DepthOnly || NoFragment || ViewDepth),
                "Missing reflected graphics stages or completion.");
            if (Name == "dEQP-VK.device_group.afr_dedicated")
            {
                CheckDedicatedGroup();
            }
            if (Name == "dEQP-VK.device_group.afr" ||
                Name == "dEQP-VK.device_group.afr_sys")
            {
                // With one physical device the two alias-capable images
                // have distinct allocations. There is no peer-device copy.
                Check(Count("Image alias created offset=0 bytes=262144" +
                    End) == 2 && Line(Api + " draw vertices=3 instances=1 " +
                        "depth=0 indexed=1 discard=0") &&
                    ColorImage(256, 256) && Uniforms > 0,
                    "Missing device group render, index draw or readback.");
            }
            if (Starts("api.get_memory_commitment."))
            {
                // Each query in the CTS uses a fresh, unbound allocation,
                // including the probes before and after the integer clears.
                bool Only = Leaf.EndsWith("_allocate_only");
                var Probes = All(@"Memory commitment bytes=0 size=[1-9]\d*" +
                    End);
                var Clears = All(@"Clear format=98 mip=0 slice=\d+ aspect=1 " +
                    "rect=0,0,256x256 draw=1" + End);
                const string Backing =
                    "Transient backing offset=0 bytes=262144 format=98";
                Check(Probes.Count == (Only ? 10 : 2) && (Only ||
                    (Line(Backing) && Clears.Count == 2 && Draws == 2 &&
                    Probes[0].Index < Clears[0].Index &&
                    Clears[1].Index < Probes[1].Index)),
                    "Missing memory commitment probes or transient clears.");
            }
            if (Starts("fragment_operations.transient_attachment_bit."))
            {
                int Format = Leaf.StartsWith("color_") ? 37 :
                    Leaf.StartsWith("depth_") ? 124 : 130;
                bool Lazy = Leaf.EndsWith("_lazy_bit");
                Check(Has(@"Transient backing offset=\d+ bytes=\d+ format=" +
                    Format + End) == Lazy && Has("Clear format=" + Format +
                    " mip=0 ") && Has("Subpass input index=0 attachment=0 ") &&
                    Line(Api + " draw vertices=6 " + Normal) &&
                    ColorImage(32, 32), "Incomplete transient load/store.");
            }
            if (Starts("api.array.oversized_array.wsi.win32."))
            {
                Check(Has("Win32 surface ") && Has(@"DXGI swapchain \d") &&
                    Line("Swapchain image usage=0x2"),
                    "Missing transfer-destination swapchain.");
            }
            if (Starts("wsi.win32.swapchain.render."))
            {
                int Windows = Leaf.StartsWith("10swapchains") ? 10 :
                    Leaf.StartsWith("2swapchains") ? 2 : 1;
                int Frames = Windows == 1 ? 600 : 180 * Windows;
                Check(Count("Win32 surface ") == Windows &&
                    Count(@"DXGI swapchain \d") == Windows &&
                    Count("Acquire image=") == Frames && Draws == Frames &&
                    Count("Binary wait=") == Frames &&
                    Count("DXGI Present hr=") == Frames &&
                    Completions >= 2 * Frames,
                    "Incomplete swapchain rendering.");
            }
            if (Starts("wsi.win32.incremental_present."))
            {
                // The CTS may recreate the swapchain or render more than one
                // configuration. Each completed configuration has 300 frames.
                int Presents = Count("DXGI Present hr=");
                Check(Has("Win32 surface ") && Has(@"DXGI swapchain \d") &&
                    Presents >= 300 && Count("Acquire image=") >= Presents &&
                    Draws >= Presents && Count("Binary wait=") >= Presents &&
                    Completions >= 2 * Presents,
                    "Missing reference presentation.");
            }
            if (Starts("wsi.win32.swapchain.destroy.retired_swapchain_present"))
            {
                Check(Count(@"DXGI swapchain \d") == 2 &&
                    Count("Acquire image=") == 2 && Has("Binary wait=") &&
                    Count("DXGI Present hr=") == 1 && Completions > 0,
                    "Missing retired swapchain presentation.");
            }
            if (Starts("query_pool.occlusion_query.get_reset_results_"))
            {
                for (int I = 0; I < 3; ++I)
                {
                    Check(Line("Query begin index=" + I) &&
                        Has($"Query available index={I} value="),
                        "Missing occlusion query or result: " + I);
                }
                const string Get =
                    @"Query get first=0 count=3 [^\r\n]* status=";
                Check(Draws > 0 && Line(Get + 0 + End + Any + Prefix +
                    "Host query reset first=0 count=3" + Then +
                    "Query reset first=0 count=3" + Then + Get + 1),
                    "Missing query result or VK_NOT_READY after host reset.");
            }
            if (Starts("api.command_buffers.record_many_draws_"))
            {
                bool Large = Leaf.EndsWith("_2");
                int Width = Large ? 512 : 128;
                int Height = Large ? 256 : 128;
                // The integer attachment clear is a separate typed draw,
                // not one of the two stencil-tested triangles per pixel.
                int Triangles = 2 * Width * Height;
                Check(Count(Api + " draw vertices=3 instances=1 depth=1 " +
                    "indexed=0 discard=0" + End) == Triangles &&
                    Count(Api + " draw vertices=3 " + Normal + End) == 1 &&
                    Draws == Triangles + 1 &&
                    Line(@"Clear format=41 mip=0 slice=\d+ aspect=1 " +
                        $"rect=0,0,{Width}x{Height} draw=1") &&
                    ColorImage(Width, Height, 41) &&
                    ColorImage(Width, Height, 130, 1) && Completions > 0,
                    "Missing recorded draws, color or stencil readback.");
            }
            if (Starts("pipeline.monolithic.sampler.exact_sampling."))
            {
                Check(Draws > 0 && Samples > 0 && ImageUploads > 0 &&
                    ImageReads > 0, "Missing exact sampling or readback.");
            }
            if (Starts("image.sample_cubemap."))
            {
                Check(Count("Attachment read mip=0 layers=6 ready=[1-6]" +
                    End) == 2 && Draws == 4 && Samples == 2 &&
                    ColorImage(8, 8) && Completions >= 4,
                    "Missing cube attachment write, sample or readback.");
            }
            if (Starts("image.subresource_layout."))
            {
                Check(Has(@"Linear image rowPitch=[1-9]\d*") &&
                    ImageUploads > 0 && ImageReads > 0 && Completions > 0,
                    "Missing linear image layout or copy.");
            }
            if (Name.Contains(".core.blit_image.") ||
                Name.Contains(".dedicated_allocation.blit_image."))
            {
                int Images = Count("Image blit complete srcMip=");
                Check(Images > 0 && Blits >= Images && ImageReads > 0 &&
                    ImageUploads > 0 && Blits == Count("Blit from="),
                    "Missing native blit or readback.");
            }
            if (Is(@"\.(buffer_to_image|image_to_buffer)(_general_layout)?" +
                @"\.2d_images\.") || Starts("image.queue_transfer."))
            {
                Check(ImageUploads > 0 && ImageReads > 0 && Completions > 0,
                    "Missing image upload, readback or completion.");
            }
            if (Is(@"\.monolithic\.blend\.format\..+\.states\."))
            {
                CheckBlend();
            }
            if (Is(@"^dEQP-VK\.texture\.compressed\.(etc2|eac)_\w+_block_2d_" +
                "(compute_)?n?pot(_mip1)?(_compute)?$") ||
                Is(Pipeline + @"(image|image_view|sampler)\..+\.format\." +
                    @"(etc2|eac)_\w+_block\."))
            {
                CheckEtc();
            }
            if (Starts("texture.filtering.") &&
                Name.Contains(".formats.d32_sfloat_s8_uint_stencil."))
            {
                Check(Has(@"Typed view format=130 to=98 layers=[1-9]") &&
                    Line(@"Sample slot=\d+ format=98") && ImageUploads > 0 &&
                    Draws > 0 && ImageReads > 0 && Completions > 0,
                    "Missing stencil view, integer sampling or readback.");
            }
            CheckDrawInputs();
            CheckFan();
            CheckDepth();
            CheckSampling();
            CheckProfileDraw();
        }

        private void CheckDrawInputs()
        {
            var Single = Regex.Match(Name, Pipeline +
                @"vertex_input\.single_attribute\." +
                @"(float|u?int|[iu]?vec[234])\.as_(r32(?:g32(?:b32(?:a32)?)?)?)_\w+_rate_instance$");
            if (Single.Success)
            {
                int Stride = Single.Groups[2].Length / 3 * 4;
                Check(Draws == 1 && ImageReads == 1 && ColorImage(16, 16) &&
                    Line("Specialization id=0 bits=1") &&
                    Line($"Instance fetch slot=0 stride={Stride} start=0") &&
                    Line("Vertex base=0 instance=0 indexed=0" + Next + Prefix +
                        Api +
                            " draw vertices=4 instances=2 depth=0 indexed=0 discard=0" +
                        Next + Prefix + Event),
                            "Missing instance attribute or draw.");
            }
            var Max = Regex.Match(Name, @"\.vertex_input\.max_attributes\." +
                @"query_max_attributes\.binding_one_to_(one|many)\.(interleaved|sequential)$");
            if (Max.Success)
            {
                int Limit = Model == "4_0" ? 16 : 32;
                int Slot = Max.Groups[1].Value == "one" ? Limit - 1 : 1;
                int Stride = Slot == 1 && Max.Groups[2].Value == "interleaved" ?
                    2 * Limit : 4;
                Check(Draws == 2 && ImageReads == 1 &&
                    Line("Specialization id=0 bits=" + Limit) &&
                    Line(
                        $"Vertex input registers={Limit} instance from base") &&
                    Line(
                        $"Instance fetch slot={Slot} stride={Stride} start={Slot * 4}") &&
                    new[] { 0, 1 }.All(I =>
                        Line($"Vertex base=0 instance={I} indexed=0" +
                        Next + Prefix + Api + " draw vertices=4 " + Normal)),
                    "Missing maximum vertex input or per-instance draw.");
            }
            var Attributes = Regex.Match(Name, Assembly + "strip$");
            bool Basic =
                Is(@"^dEQP-VK\.draw\.renderpass\.basic_draw\.draw_indexed\.triangle_strip\.\d+$");
            bool Indexed =
                Is(@"^dEQP-VK\.draw\.renderpass\.indexed_draw\.draw_(instanced_)?" +
                "indexed_triangle_(strip|list)(_offset_(minus_one|negative_large))?" +
                "(_with_bind_offset)?(_with_alloc_offset)?$");
            bool Simple =
                Is(@"^dEQP-VK\.draw\.renderpass\.simple_draw\.simple_draw_" +
                "(instanced_)?triangle_(strip|list)$");
            if (!Attributes.Success && !Basic && !Indexed && !Simple)
            {
                return;
            }
            Check(Draws > 0 && ImageReads > 0 && Completions > 0,
                "Missing draw, image readback or completion.");
            if (!Simple && Name.Contains("triangle_strip"))
            {
                int Bytes = Attributes.Success ? Number(Attributes, 2) / 8 : 4;
                int Restart = RestartFlag(Attributes);
                var Strips = All(@"Indexed strip count=(\d+) " +
                    $"indexBytes={Bytes} restart={Restart}" + End);
                bool Widen = Bytes == 2 && Restart == 0;
                string Stream = Api + " stream output R16 to R32 count=";
                Check(Strips.Count == Draws && Count(Stream) == (Widen ? Draws :
                    0),
                    "Missing indexed strip or inconsistent stream output.");
                foreach (Match Strip in Strips)
                {
                    int Vertices = Number(Strip, 1);
                    Check((!Widen || Line(Stream + Vertices)) &&
                        Line($"{Api} draw vertices={Vertices} " +
                            @"instances=\d+ depth=\d indexed=1 discard=0"),
                        "Missing GPU index conversion or draw.");
                }
            }
            if (Indexed || Simple)
            {
                int Base = Simple ? 2 : Name.Contains("offset_minus_one") ? -1 :
                    Name.Contains("offset_negative_large") ? -13 : 13;
                int Instance = Name.Contains("instanced") ? 2 : 0;
                Check(Line($"Vertex base={Base} instance={Instance} indexed=" +
                    (Indexed ? 1 : 0)), "Missing vertex or instance base.");
            }
        }

        private static int RestartFlag(Match Attributes) =>
            Attributes.Groups[1].Value == "restart" &&
            Attributes.Groups[3].Value != "restart_disabled_" ? 1 : 0;

        private void CheckSampling()
        {
            var Limit = Regex.Match(Name, Pipeline +
                @"descriptor_limits\.fragment_shader\.(samplers|sampled_images|" +
                @"uniform_buffers|storage_buffers|storage_images)_(\d+)$");
            if (Limit.Success)
            {
                var (Type, Read) = Limit.Groups[1].Value switch
                {
                    "samplers" => (1, "Sample slot=0 format=37"),
                    "sampled_images" => (2,
                        "Graphics image t0 format=37 storage=0"),
                    "storage_images" => (3,
                        "Graphics image t0 format=37 storage=1"),
                    "uniform_buffers" => (6, "Uniform slot=0 bytes=16"),
                    _ => (7, "Graphics storage t48 bytes=16")
                };
                Check(Draws == 1 && ImageReads > 0 && ColorImage(32, 32) &&
                    Line("SM4 descriptor set=0 binding=" + (Number(Limit,
                        2) - 1) +
                        " element=0 type=" + Type) && Line(Read) &&
                    Line(Api + " draw vertices=6 " + Normal),
                    "Missing graphics descriptor, last binding or draw.");
            }
            bool Exact = Is(Pipeline +
                @"sampler\.exact_sampling\.r8g8b8a8_uint\." +
                @"(gradient|solid_color)\.(un)?normalized_coords\.(centered|edge_left|edge_right)$");
            if (Exact || Is(Pipeline +
                @"image\.(suballocation|dedicated_allocation)\." +
                @"sampling_type\.(combined|separate)\." +
                @"view_type\.(cube|3d)\.format\.(r8g8b8a8|r16g16b16a16|r32(g32(b32a32)?)?)_[us]int\." +
                @"count_1\.size\.(13x13|11x11x11)$"))
            {
                bool Separate = Name.Contains(".sampling_type.separate.");
                string Mask = Separate ? "0x8000" : "0x1";
                Check(Draws == (Exact ? 2 : 1) && ImageReads == 1 &&
                    ImageUploads > 0 &&
                    Line("SM4 integer point sampling mask=" + Mask) &&
                    Line("SM4 point states t60 mask=" + Mask) &&
                    Has(Api + " draw vertices=" + (Exact ? 6 : 36) + " ") &&
                    Has(Api + " image read format=" + (Exact ? 41 : 37) +
                        " ") &&
                    (Separate ?
                        Line("Graphics sampler s15 immutable=0 element=0") &&
                        Line(@"Graphics image t0 format=\d+ storage=0") :
                        Has("Sample slot=0 format=")),
                            "Missing integer sample or state table.");
            }
            if (!Starts("binding_model.shader_access.") ||
                !Name.Contains(".primary_cmd_buf.bind.")) { return; }
            if (Is(@"\.(vertex|fragment)\.single_descriptor\."))
            {
                Check(Draws > 0 && ImageReads > 0 &&
                    (!Name.Contains(".uniform_buffer.") || Uniforms > 0) &&
                    (!Name.Contains(".uniform_texel_buffer.") ||
                        Has("Uniform texel slot=")) &&
                    (!Name.Contains(".combined_image_sampler_") || Samples > 0),
                    "Missing descriptor binding, draw or image readback.");
            }
            if (Name.Contains(".primary_cmd_buf.bind.with_template."))
            {
                Check(Has(
                    @"vkUpdateDescriptorSetWithTemplate entries=[1-9]\d*") &&
                    (!Is(
                        @"\.combined_image_sampler_\w+\.fragment\.descriptor_array\.") ||
                    (Has(
                        @"Pixel array slot=\d+ textures=\d+ states=[1-9]\d*") &&
                        Draws > 0 && ImageReads > 0)),
                            "Missing descriptor template update.");
            }
            if (Is(
                @"\.primary_cmd_buf\.bind\.(with_template\.)?(combined_image_)?" +
                @"sampler_(im)?mutable\.(vertex|fragment)\.(single_descriptor|descriptor_array)\."))
            {
                bool Array = Name.Contains(".descriptor_array.");
                bool Separate = Is(@"\.sampler_(im)?mutable\.");
                int Fixed = Name.Contains("_immutable.") ? 1 : 0;
                Check(Draws == 1 && ImageReads > 0 && ColorImage(128, 128) &&
                    Line(Api + " draw vertices=24 " + Normal) &&
                    (Separate ? Line("Graphics image t0 format=37 storage=0") :
                        Array ? Line("Pixel array slot=0 textures=2 states=2") :
                            Samples > 0),
                    "Missing graphics sample, array, draw or result.");
                for (int N = 0; Separate && N < (Array ? 2 : 1); ++N)
                {
                    Check(Line(
                        $"Graphics sampler s{15 - N} immutable={Fixed} element={N}"),
                        "Missing sampler or wrong array element.");
                }
            }
        }

        private void CheckDepth()
        {
            bool Mips = Is(Pipeline + @"render_to_image\.core\.2d\.mipmap\." +
                "(r8g8b8a8_unorm|r32g32b32a32_sfloat)(_d16_unorm)?$");
            bool D16 = Name.Contains("d16_unorm");
            if (Mips)
            {
                bool Rgba = Name.Contains("r8g8b8a8");
                int Color = Rgba ? 37 : 109;
                Check(Draws == 6 && DepthDraws == (D16 ? 6 : 0),
                    "Missing mip draws.");
                for (int I = 0; I < 6; ++I)
                {
                    int W = Math.Max(1, 44 >> I);
                    int H = Math.Max(1, 23 >> I);
                    var Size = $" mip={I} size={W}x{H}";
                    Check(Line("Framebuffer format=" + Color + Size) &&
                        (!D16 || Line("Framebuffer format=124" + Size)) &&
                        ColorImage(W, H, Color, Rgba ? 4 : 16),
                        "Missing mip attachment or readback: " + I);
                }
                if (!D16)
                {
                    return;
                }
            }
            bool Precise =
                Is(@"^dEQP-VK\.glsl\.precise\.extended_instructions\." +
                "(cross|distance|dot|mix|smoothstep)_highp_highp$");
            bool Compare = Is(Pipeline +
                @"depth\.format\.(d16_unorm|d32_sfloat)\." +
                @"compare_ops\.triangle_list_(?!.*bounds)");
            bool Sample = Is(Pipeline +
                @"sampler\.view_type\.2d\.format\.(d16_unorm|d32_sfloat)\." +
                @"(mag_filter|min_filter|mipmap|address_modes)\.(?!.*compute)");
            bool Layers =
                Is(@"\.(core|dedicated_allocation)\.image_to_image\.array\." +
                "array_to_array_whole_mipmap_" +
                "(d16_unorm|d32_sfloat)$");
            bool Copy =
                Is(@"\.(core|dedicated_allocation)\.(image_to_image|blit_image)\." +
                @"all_formats\.depth_stencil\." +
                @"(2d|2d_to_2d)\.(d16_unorm_d16_unorm|d32_sfloat_d32_sfloat)\.");
            var Shadow = Regex.Match(Name,
                @"^dEQP-VK\.texture\.shadow\.2d\.[^.]+\." +
                @"(?!sparse_)(\w+)_(d16_unorm|d32_sfloat)$");
            if (Shadow.Success)
            {
                var Ops = new[] { "never", "less", "equal", "less_or_equal",
                    "greater",
                    "not_equal", "greater_or_equal", "always" };
                int Op = 1 + Array.IndexOf(Ops, Shadow.Groups[1].Value);
                Check(Op > 0 && Line(Api + " comparison sampler op=" + Op),
                    "Missing depth comparison sampler.");
            }
            if (!Precise && !Compare && !Sample && !Layers && !Copy &&
                !Shadow.Success && !Mips) { return; }
            int Format = D16 ? 124 : 126;
            string Type = D16 ? "53 dsv=55" : "39 dsv=40";
            Check(Line($"{Api} depth format={Format} resource={Type} mip=0") &&
                ImageReads > 0 && Completions > 0,
                    "Missing depth view or readback.");
            if (Precise || Compare)
            {
                Check(DepthDraws == (Precise ? 2 : 4) &&
                    Has($"Framebuffer format={Format} mip=0 ") &&
                    Has(Api + " image read format=37 "),
                        "Missing depth attachment.");
            }
            if (Sample || Shadow.Success)
            {
                Check(Draws > 0 && ImageUploads > 0 &&
                    Line(@"Sample slot=\d+ format=" + Format),
                        "Missing depth sampling.");
            }
            if (Compare || Copy || Layers)
            {
                var Reads = All($"{Api} image read format={Format} " +
                    @"width=(\d+) height=\d+ pitch=(\d+)" + End);
                Check(Reads.Count > 0 && Reads.Cast<Match>().All(Read =>
                    Number(Read, 2) == (D16 ? 2 : 4) * Number(Read, 1)),
                    "Missing or incorrectly sized depth readback.");
            }
            if (Layers || Copy)
            {
                Check(ImageUploads > 0 && Blits > 0 &&
                    Has($"Blit from={Format} to={Format} filter=0 "),
                    "Missing nearest depth transfer.");
            }
            if (Copy && Name.Contains(".image_to_image."))
            {
                Check(Line($"Depth copy format={Format} srcMip=0 dstMip=0"),
                    "Missing depth copy.");
            }
            for (int I = 0; Layers && I < 6; ++I)
            {
                Check(Count(
                    $"Depth copy format={Format} srcMip={I} dstMip={I}" +
                    End) == 16, "Missing depth array layer or mip copy.");
            }
        }
    }
}
