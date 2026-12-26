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
        private void CheckPassLog(
            bool Depth,
            bool ColorOutput,
            bool LoadClear,
            int IntegerFormat)
        {
            int Steps = Name.Contains(".input.") ? 2 : 1;
            int Quads = Leaf.Contains("draw") ? Steps : 0;
            int Clears = Leaf.Contains("clear") ? Steps : 0;
            int Colors = !Depth ? Clears : ColorOutput && Clears != 0 ? 1 : 0;
            string[] FindMessages(string Start) => Messages.Where(Item =>
                Item.StartsWith(Start, StringComparison.Ordinal)).ToArray();
            var Images = FindMessages("Image is cleared to ");
            var Loads = FindMessages("Attachment is cleared to ");
            var Rectangles = FindMessages("Clearing color attachment 0. ");
            Check(Node["Result"].InnerText == "Pass" &&
                Images.Length == (ColorOutput ? 2 : 1) &&
                Loads.Length == (LoadClear ? 1 : 0) &&
                Messages.Count(Item => Item ==
                    "Subpass uses inlined commands") == Steps &&
                FindMessages("Rendering grid quad to ").Length == Quads &&
                Rectangles.Length == Colors &&
                FindMessages("Clearing depth stencil attachment.").Length ==
                    Clears - Colors &&
                Messages.Contains("Reference images fill undefined pixels " +
                    "with 3x3 grid pattern."),
                "Missing render pass operations or reference generation.");
            if (IntegerFormat != 0)
            {
                // Only the first attachment is integer. Match the first
                // channel printed by the driver to each random CTS value.
                var Values = Images.Take(1).Concat(Loads).Concat(
                    Rectangles.Take(ColorOutput ? 1 : Clears));
                var Expected = Values.Select(Item => Regex.Match(Item,
                    @"(?: cleared to |, Color: )\(([01])[,)]"));
                Check(Expected.All(Item => Item.Success) &&
                    Sequence("Integer clear ", Expected.Select(Item =>
                        $"Integer clear format={IntegerFormat} level=0 " +
                        "bits=0000000" + Item.Groups[1].Value)),
                    "Incorrect integer attachment clear values.");
            }
        }

        private void CheckSampleCopies(
            int Format,
            int Draws)
        {
            // Packed targets also round through a peer and back after each
            // draw. Those copies cannot stand in for the input snapshot.
            string Path = "";
            for (int I = 0; I < 4; ++I)
            {
                Path += $"Blit from={Format} to={Format} filter=0 size=64x64" +
                    Then + Api + " samples=4 mask=0x" + (1 << I) + Then +
                    Api + " blit vertices=3 " + Normal + Then;
            }
            int Rounding = Format == 4 && Draws != 0 ? 2 * (Draws + 1) : 0;
            Path += "Sample copy count=4 format=" + Format + Then + Event;
            Check(Count(Path + End) == Rounding + Draws &&
                Count(Path + Then + "Subpass snapshot index=0 attachment=0" +
                    End) == Draws, "Missing multisample feedback copy.");
        }

        private void CheckPassFormats()
        {
            var Parts = Name.Split('.');
            bool Second = Parts[2] == "renderpass2";
            bool Dedicated = Parts[3] == "dedicated_allocation";
            string Key = Parts[5];
            int Format = Test.Profile.CoreFormats[Key];
            bool Input = Parts[6] == "input";
            bool Feedback = Leaf.StartsWith("self_dep_",
                StringComparison.Ordinal);
            bool ColorOutput = Input && !Feedback;
            bool Draw = Leaf.Contains("draw");
            bool Clear = Leaf.Contains("clear");
            bool DepthRead = Leaf.EndsWith("_depth_read_only");
            bool StencilRead = Leaf.EndsWith("_stencil_read_only");
            bool Depth = Key.StartsWith("d", StringComparison.Ordinal);
            bool Stencil = Key.Contains("_s8_");
            int Aspects = Stencil ? 6 : Depth ? 2 : 1;
            int Samples = Leaf.EndsWith("_ms") ? 4 : 1;
            int Steps = Input ? 2 : 1;
            int Load = Parts[Input ? 7 : 6] switch
            {
                "load" => 0,
                "clear" => 1,
                _ => 2
            };
            int Store = Input && Parts[8] == "dont_care" ? 1 : 0;
            int Layout = DepthRead ? 1000117000 : StencilRead ? 1000117001 :
                Feedback ? 1 : 5;
            int Initial = !Input ? Layout : Depth ? 3 : 2;
            string StencilOps = Depth && (!Feedback || DepthRead ||
                StencilRead) ? $"{Load},{Store}" : "2,1";
            var Expected = new List<string>
            {
                "Render pass version=" + (Second ? 2 : 1) +
                    $" subpasses={Steps} views=0x0",
                $"Framebuffer format={Format} mip=0 size=64x64"
            };
            if (ColorOutput)
            {
                Expected.Add("Framebuffer format=37 mip=0 size=64x64");
            }
            Expected.Add($"Attachment first use index=0 format={Format} " +
                $"samples={Samples} layout={Initial} load={Load} " +
                $"store={Store} stencil={StencilOps}");
            if (Input)
            {
                int Mask = Second || Leaf.Contains("_use_input_aspect") ?
                    Aspects : 0;
                Expected.Add("Input reference subpass=1 index=0 " +
                    $"attachment=0 layout={Layout} aspects={Mask} feedback=" +
                    (Feedback ? 1 : 0));
                if (ColorOutput)
                {
                    Expected.Add("Attachment first use index=1 format=37 " +
                        "samples=1 layout=2 load=2 store=0 stencil=2,1");
                }
                Expected.Add("Next subpass index=1 color=" + (ColorOutput ?
                    "1 depth=4294967295" : Depth ? "4294967295 depth=0" :
                    "0 depth=4294967295"));
            }

            // Strict images are initialized independently of the load op.
            bool Integer = !Depth &&
                (Key.Contains("_uint") || Key.Contains("_sint"));
            bool Typed = Key == "r5g6b5_unorm_pack16" || Integer;
            CheckPassLog(Depth, ColorOutput, Load == 1, Integer ? Format : 0);
            string Region(
                int Target,
                int Aspect) => $"Clear format={Target} mip=0 " +
                    $"slice=4294967295 aspect={Aspect} rect=";
            string Full = Region(Format, Aspects) + "0,0,64x64 draw=" +
                (Typed ? 1 : 0);
            Expected.Add(Full);
            if (ColorOutput)
            {
                Expected.Add(Region(37, 1) + "0,0,64x64 draw=0");
            }
            if (Load == 1)
            {
                int Mask = Stencil && Feedback && !DepthRead && !StencilRead ?
                    2 : Aspects;
                Expected.Add(Mask == Aspects ? Full :
                    Region(Format, Mask) + "0,0,64x64 draw=0");
            }
            int Writable = DepthRead ? 4 : StencilRead ? 2 : Aspects;
            int Lanes = Model == "4_0" ? Samples : 1;
            const string Snapshot = "Subpass snapshot index=0 attachment=0";
            const string Read = "Subpass input index=0 attachment=0 t";
            var Stages = new List<string>();
            for (int Step = 0; Step < Steps; ++Step)
            {
                bool Target = Step == 1 && ColorOutput;
                if (Clear)
                {
                    int Mask = Target ? 1 : Input && Step == 0 ? Aspects :
                        Writable;
                    Expected.Add(Region(Target ? 37 : Format, Mask) +
                        Step * 21 + ",0,28x28 draw=1");
                }
                if (!Draw)
                {
                    continue;
                }
                // With only stencil replacement there is no fragment
                // output, so the factory emits no subpassLoad at all.
                bool Reads = Step == 1 && !(Feedback && DepthRead);
                bool Both = Stencil && !DepthRead && !StencilRead;
                int Resources = !Reads ? 0 : Both || Lanes == 4 ? 2 : 1;
                Stages.Add($"Graphics profile=ps_{Model} verified bindings=" +
                    Resources);
                Stages.Add($"Graphics profile=vs_{Model} verified bindings=0");
                int Repeats = Step == 0 ? 1 : Lanes;
                for (int I = 0; I < Repeats; ++I)
                {
                    if (Reads)
                    {
                        if (Feedback && !StencilRead)
                        {
                            Expected.Add(Snapshot);
                        }
                        if (!StencilRead)
                        {
                            Expected.Add(Read + "64 aspect=" +
                                (Depth ? 2 : 1));
                        }
                        if (Stencil && !DepthRead)
                        {
                            Expected.Add("Aspect sample format=98 count=1 " +
                                "mip=0");
                            Expected.Add(Read + (StencilRead ? 64 : 65) +
                                " aspect=4");
                        }
                    }
                    string Quad = Api + " draw vertices=6 instances=1 depth=" +
                        (Depth && !Target ? 1 : 0) + " indexed=0 discard=0";
                    if (Samples == 4)
                    {
                        string Mask = Repeats == 1 ? "FFFFFFFF" :
                            (1 << I).ToString();
                        Check(Line(Api + " samples=4 mask=0x" + Mask + Then +
                            Quad), "Missing per-sample rasterization.");
                    }
                    Expected.Add(Quad);
                }
            }
            // Limit reflection to the application pipelines. Typed clears,
            // aspect extraction and resolves can all compile shaders later.
            var First = Find("Attachment first use ");
            Check(First.Success && Sequence("Graphics profile=", Stages,
                Text.Substring(0, First.Index)),
                "Incorrect render pass shader stages or input bindings.");
            if (Samples == 4)
            {
                CheckSampleCopies(Format, Draw ? Lanes : 0);
                Expected.Add($"Resolve samples=4 format={Format} size=64x64");
            }

            // DONT_CARE limits the reference comparison, not the copies.
            // The two aspects have separate host buffers and row pitches.
            var Buffers = new List<int>();
            void Copy(
                int Source,
                int Aspect,
                int Pitch)
            {
                int Native = Source == 4 ? 74 : Source;
                if (Source == Format &&
                    Key.StartsWith("b8g8r8a8_", StringComparison.Ordinal) &&
                    Has("BGRA transfer swizzle"))
                {
                    Native = 37;
                }
                string Result = $"Image to buffer format={Source} " +
                    $"aspect={Aspect} mip=0 size=64x64 pitch={Pitch}";
                Check(Line(Api + $" image read format={Native} width=64 " +
                    $"height=64 pitch={Pitch}" + Then + Event + Then + Result),
                    "Missing completed attachment readback.");
                Expected.Add(Result);
                Buffers.Add(Pitch * 64);
            }
            int Bits = Depth ? (Format == 124 ? 16 : 32) :
                Regex.Matches(Key, @"[rgba](\d+)").Cast<Match>()
                    .Sum(Item => Number(Item, 1));
            Copy(Format, Depth ? 2 : 1, Bits / 8 * 64);
            if (Stencil)
            {
                Copy(Format, 4, 64);
            }
            if (ColorOutput)
            {
                Copy(37, 1, 256);
            }
            if (Draw)
            {
                Buffers.AddRange(Enumerable.Repeat(48, Steps));
            }
            int Images = (ColorOutput || Samples == 4) ? 2 : 1;
            int Bound = Dedicated ? Images : 0;
            Check(Count("Dedicated image bound ") == Bound &&
                Count("Dedicated image allocation ") == Bound &&
                Count("Dedicated buffer allocation ") ==
                    (Dedicated ? Buffers.Count : 0) &&
                Sequence("Dedicated buffer bound ", Dedicated ?
                    Buffers.Select(Size => "Dedicated buffer bound bytes=" +
                        Size) : Enumerable.Empty<string>()),
                "Incorrect render pass image or buffer allocations.");
            int Rectangles = (Clear ? Steps : 0) +
                (Typed ? (Load == 1 ? 2 : 1) : 0);
            int ClearShaders = Rectangles == 0 ? 0 :
                Clear && ColorOutput && (Depth || Typed) ? 2 : 1;
            string IntegerClear = $"Integer clear format={Format} level=0 " +
                "bits=0000000[01]";
            string ClearPath = $"Graphics profile=ps_{Model} verified " +
                "bindings=1" + Then + (Integer ?
                    "(?:" + IntegerClear + Then + ")?" : Samples == 4 ?
                    Api + " samples=4 mask=0xFFFFFFFF" + Then : "");
            int ColorClears = Clear && ColorOutput ? 1 : 0;
            Check(Count(ClearPath + Api + " draw vertices=3 ") ==
                    ClearShaders &&
                Count(IntegerClear + End) ==
                    (Integer ? Rectangles - ColorClears : 0) &&
                Count(Api + " draw vertices=3 ") - Swizzles == Rectangles &&
                Sequence("Render pass version=|Framebuffer format=|" +
                    "Attachment first use |Input reference |Next subpass |" +
                    "Clear format=|Subpass (input|snapshot) |Aspect sample |" +
                    "Resolve samples=|Image to buffer |" + Api +
                    " draw vertices=6 ", Expected),
                "Incorrect attachments, clears, subpass draws or copies.");
        }
    }
}
