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
        private void CheckProfileDraw()
        {
            string Code = "DXBC ps_" + Model + " ";
            int Required = 1;
            int Images = 1;
            if (Is(@"^dEQP-VK\.glsl\.derivate\.dfd[xy]fine\." +
                @"(linear|in_function|fbo(_float|_msaa4)?|texture|" +
                @"(static|uniform)_(if|loop|switch))\."))
            {
                CheckDerivative(Code);
            }
            else if (Model != "5_0" && Is(@"\.multisample_shader_builtin\." +
                @"sample_mask\.pattern\.\d+_\d+_1\.samples_4$"))
            {
                // Both SM4 profiles must read actual primitive coverage.
                // The mark draws cannot substitute for the application draw.
                int Marks = Count("Raster coverage t68 samples=4 mask=0xA" + End);
                Images = 5;
                Required = Images + Marks;
                Check(Marks > 0 && Marks == Count("Raster coverage ") &&
                    Count(Api + " samples=4 mask=0xA" + End) >= 2 * Marks &&
                    Line(Code + "raster mask=t68 samples=4") &&
                    Line(Code + @"ld_ms=[1-9]\d*") &&
                    !Has("SM4 sample coverage lowered"),
                    "Missing per-primitive sample coverage or mask loads.");
            }
            else if (Model == "4_0" &&
                Is(@"\.multisample\.sampled_image\.\d+x\d+_4\." +
                    @"(r8g8b8a8_unorm|r32g32b32a32_sfloat)\.samples_4$"))
            {
                Required = 5;
                Check(Line(Code + @"ld_ms=[1-9]\d*") && Blits >= 16 &&
                    Line("SM4 sample array first=0 layers=4 samples=4 planes=0"),
                    "Missing four-layer per-sample array projection.");
            }
            else if (Model == "4_0")
            {
                return;
            }
            else if (Is(@"^dEQP-VK\.texture\.shadow\.(2d_array|cube_array)\."))
            {
                Check(Line(Code + @"comparison samples=[1-9]\d*") &&
                    (!Name.Contains(".cube_array.") ||
                        Line(
                            @"Cube array cubes=[1-9]\d* levels=\d+ dimension=10")),
                    "Missing native array comparison sampling.");
            }
            else if ((Starts("pipeline.monolithic.image.suballocation.") ||
                Starts("pipeline.monolithic.image.dedicated_allocation.")) &&
                Name.Contains(".view_type.cube_array."))
            {
                int Dimension = Is(@"_[us]int(_pack32)?\.count_") ? 5 : 10;
                int Cubes = int.Parse(Leaf.Split('_').Last()) / 6;
                int Levels = 0;
                for (int Size = int.Parse(Leaf.Split('x')[0]); Size > 0;
                    Size >>= 1)
                {
                    ++Levels;
                }
                Check(Line($"Cube array cubes={Cubes} levels={Levels} " +
                    $"dimension={Dimension}"),
                    "Missing cube array or integer face SRV.");
            }
            else if (Name.Contains(".attachment_write_mask.attachment_count_"))
            {
                Images = int.Parse(Name.Split('.')[5].Split('_').Last());
                Required = Images + 1;
                string Device = Api == "D3D10" ? @"D3D10\.1" : Api;
                Check(Images == 1 || Line(Device +
                    " independent blend targets=" + Images),
                    "Missing independent attachment states.");
            }
            else if (Is(@"\.multisample_shader_builtin\.sample_mask\." +
                @"(write|pattern)\.\d+_\d+_1\.samples_4$"))
            {
                Required = Images = 5;
                string Flow = Name.Contains(".write.") ? "output" : "input";
                Check(Line(Code + Flow + "=SV_Coverage") &&
                    !Has("SM4 sample coverage lowered"),
                        "Missing native sample mask.");
            }
            else if (Is(@"\.multisample\.sampled_image\.\d+x\d+_4\." +
                @"(r8g8b8a8_unorm|r32g32b32a32_sfloat)\.samples_4$"))
            {
                Required = 6;
                Check(Line(Code + @"ld_ms=[1-9]\d*") &&
                    Line("SM4 sample copy " +
                    "type=5 first=0 layers=4 base=0 levels=1"),
                    "Missing multisampled array or native sample loads.");
            }
            else
            {
                return;
            }
            Check(Draws >= Required && ImageReads >= Images &&
                VertexShaders > 0 && PixelShaders > 0 && Completions > 0,
                "Missing profile-specific execution or readback.");
        }

        private void CheckDerivative(string Code)
        {
            bool X = Name.Contains(".dfdxfine.");
            string Axis = X ? "x" : "y";
            if (Model == "5_0")
            {
                Check(Line(Code + "derivative=dd" + Axis + "_fine"),
                    "Missing native fine derivative.");
                return;
            }
            // Both the weighted varying and reciprocal W need a slope.
            // Check parity, perspective division and the coordinate mask
            // in the compiled program, not just the translator's message.
            var Ops = Find(Code + @"ddx=(\d+) ddy=(\d+) ftou=1 and=1 div=1 " +
                @"sample_d=(\d+)" + End);
            var Position = Find(Code + @"position mask=(\d+)" + End);
            int Mask = X ? 9 : 10;
            Check(Line("SM4 adjacent fragment derivative axis=" + Axis) &&
                Position.Success && (Number(Position, 1) & Mask) == Mask &&
                Ops.Success && Number(Ops, X ? 1 : 2) >= 2 &&
                (!Name.Contains(".texture.") || (Number(Ops, 3) > 0 &&
                    ImageUploads > 0 && Samples > 0)),
                "Missing adjacent fragment evaluation.");
        }

        private bool Sequence(string Filter, IEnumerable<string> Expected,
            string Trace = null)
        {
            return Regex.Matches(Trace ?? Text,
                Prefix + "((?:" + Filter + @")[^\r\n]*)" + End).Cast<Match>()
                .Select(Item => Item.Groups[1].Value).SequenceEqual(Expected);
        }

        private void CheckBlend()
        {
            int Layout = Name.Split('.')[5] switch
            {
                "r5g6b5_unorm_pack16" => 1,
                "a1r5g5b5_unorm_pack16" => 2,
                "b4g4r4a4_unorm_pack16" => 3,
                _ => 0
            };
            int Blends = Layout == 0 ? 4 : 8;
            Check(Count(Api + " blend mask=") == Blends && ImageReads > 0 &&
                Draws == Blends + (Layout == 0 ? 0 : 1),
                    "Missing native blend.");
            if (Layout == 0)
            {
                return;
            }
            int Format = Layout == 1 ? 4 : Layout == 2 ? 8 : 3;
            string Draw = Api + " draw vertices=3 " + Normal;
            string Blit = Api + " blit vertices=3 " + Normal;
            var Expected = new List<string>
            {
                $"Clear format={Format} mip=0 slice=4294967295 aspect=1 " +
                    "rect=0,0,32x32 draw=1",
                $"SM4 packed layout={Layout} operation=0", Draw
            };
            var Equations = Leaf.Split('-');
            Check(Equations.Length == 4, "Expected four CTS blend equations.");
            int Quad = 0;
            foreach (int Mask in new[] { 3, 6, 12, 15 })
            {
                // Constant color and replicated constant alpha cannot share
                // D3D's single blend factor. MIN and MAX ignore both factors.
                bool Separate = Regex.IsMatch(Equations[Quad++],
                    @"^color_((1m)?cc_(1m)?ca|(1m)?ca_(1m)?cc)_" +
                    "(add|sub|rsub)_alpha_");
                string Blend = $"{Api} blend mask={Mask} separate=" +
                    (Separate ? 1 : 0);
                Expected.Add("Packed split primitives=2 instances=1 width=3");
                for (int I = 0; I < 2; ++I)
                {
                    Expected.AddRange(new[] { Blend, Draw, Event });
                    if (Mask == 3 && I == 0)
                    {
                        Expected.Add($"SM4 packed layout={Layout} operation=4");
                    }
                    Expected.AddRange(new[] {
                        $"Blit from={Format} to={Format} filter=0 size=32x32",
                        Blit, Event });
                }
            }
            Expected.AddRange(new[] { Event,
                $"SM4 packed layout={Layout} operation=2",
                $"Blit from={Format} to=74 filter=0 size=32x32", Blit, Event,
                Api + " image read format=74 width=32 height=32 pitch=64",
                    Event });
            Check(Sequence(
                "Clear format=|SM4 packed |Packed split |Blit from=|" +
                Api + "( blend | draw | blit | image read |_QUERY_EVENT )",
                    Expected) &&
                ImageReads == 1 && Blits == 9 && Completions == 19,
                "Incomplete packed clear, blend, quantization or readback.");
        }

        private void CheckFan()
        {
            int Calls = 1, Unit = 0, Restart = 0, Discard = 0, Indirect = 0;
            int Vertices;
            int[] Parts;
            var Basic = Regex.Match(Name,
                @"^dEQP-VK\.draw\.renderpass\.basic_draw\." +
                @"draw(_indexed)?(_indirect)?\.triangle_fan\.(1|3|17|45)(_(single|multi)_command)?$");
            var Attributes = Regex.Match(Name, Assembly + "fan$");
            if (Basic.Success)
            {
                if (Basic.Groups[1].Success)
                {
                    Unit = 4;
                }
                if (Basic.Groups[5].Value == "multi")
                {
                    Calls = 2;
                }
                if (Basic.Groups[2].Success)
                {
                    Indirect = Calls;
                }
                Vertices = 1 + Number(Basic, 3);
                Parts = new[] { Vertices - 2 };
            }
            else if (Attributes.Success)
            {
                Unit = Number(Attributes, 2) / 8;
                Restart = RestartFlag(Attributes);
                Vertices = 12;
                Parts = new[] { 10 };
                switch (Attributes.Groups[3].Value)
                {
                    case "restart_disabled_":
                        Calls = 2;
                        Vertices = 4;
                        Parts = new[] { 2 };
                        break;
                    case "restart_all_":
                        Vertices = 10;
                        Parts = Array.Empty<int>();
                        break;
                    case "" when Restart != 0:
                        Vertices = 16;
                        Parts = new[] { 1, 3, 4 };
                        break;
                }
            }
            else if (Is(
                @"^dEQP-VK\.rasterization\.(culling\.(front|back|both)_triangle_fan" +
                @"(_reverse)?|(flatshading|interpolation\.(basic|projected)|" +
                @"primitives\.no_stipple)\.triangle_fan)$"))
            {
                Discard = Name.Contains(".both_") ? 1 : 0;
                if (!Name.Contains(".culling."))
                {
                    Calls = 3;
                }
                Vertices = Name.Contains(".primitives.") ? 5 : 6;
                Parts = new[] { Vertices - 2 };
            }
            else
            {
                return;
            }
            string Trace = Text;
            if (Swizzles != 0)
            {
                string Swizzle = Prefix + "BGRA transfer swizzle" + Next +
                    Prefix + Api + " draw vertices=3 " + Normal + End;
                Check(Name.EndsWith("restart_disabled_triangle_fan") &&
                    Swizzles == 8 && Regex.Matches(Text, Swizzle).Count == 8,
                    "Unexpected BGRA transfer in a fan draw.");
                Trace = Regex.Replace(Text, Swizzle, "");
            }
            var Expected = new List<string>();
            int Indexed = Unit == 0 ? 0 : 1;
            int Actual = 0;
            for (int I = 0; I < Calls; ++I)
            {
                Expected.Add(
                    $"Assemble list kind=2 count={Vertices} indexed={Indexed} " +
                    $"restart={Restart} unit={Unit}");
                foreach (int Part in Parts.Where(Value => Value != 0))
                {
                    ++Actual;
                    Expected.Add($"{Api} list stream count={Part} width=3");
                    Expected.Add(
                        $"{Api} draw vertices={3 * Part} instances=1 depth=0 " +
                        $"indexed=1 discard={Discard}");
                }
            }
            Check(Sequence("Assemble list |" + Api + "( list stream | draw )",
                Expected, Trace) &&
                    Count("Indirect draw indexed=") == Indirect &&
                Draws == Actual && ImageReads > 0 && Completions >= 2,
                "Missing fan segments, stream output, list draw or readback.");
        }

        private static (int Format, int Raw, int Bytes) EtcLayout(string Name)
        {
            string[] Kinds = { "etc2_r8g8b8_unorm", "etc2_r8g8b8_srgb",
                "etc2_r8g8b8a1_unorm", "etc2_r8g8b8a1_srgb",
                    "etc2_r8g8b8a8_unorm",
                "etc2_r8g8b8a8_srgb", "eac_r11_unorm", "eac_r11_snorm",
                "eac_r11g11_unorm", "eac_r11g11_snorm" };
            int Kind = Array.IndexOf(Kinds, Name);
            Check(Kind >= 0, "Unknown ETC block layout.");
            bool Wide = Kind == 4 || Kind == 5 || Kind == 8 || Kind == 9;
            return (147 + Kind, Wide ? 107 : 101, Wide ? 16 : 8);
        }

        // CopyCompressedImageToBuffer uses the default allocator in both
        // groups. It uploads the entire pyramid in level-major order, then
        // reuses a single level-zero buffer for each individual read.
        private void CheckCompressedCopies()
        {
            var Shape = Regex.Match(Leaf, @"^mip_copies_((?:etc2|eac)_\w+)" +
                @"_block_(64)x(64|192)(?:_([25])_layers)?$");
            Check(Shape.Success, "Unknown compressed copy parameters.");
            var (Format, Raw, Bytes) = EtcLayout(Shape.Groups[1].Value);
            int Width = Number(Shape, 2);
            int Height = Number(Shape, 3);
            int Layers = Shape.Groups[4].Success ? Number(Shape, 4) : 1;
            var Levels = new List<(int Width, int Height, int X, int Y)>();
            for (int I = 0; (Math.Max(Width, Height) >> I) != 0; ++I)
            {
                int W = Math.Max(1, Width >> I);
                int H = Math.Max(1, Height >> I);
                Levels.Add((W, H, (W + 3) / 4, (H + 3) / 4));
            }
            int Stride = Levels.Sum(Mip => Mip.X * Mip.Y * Bytes);
            int ReadBytes = Levels[0].X * Levels[0].Y * Bytes;
            var Uploads = new List<string>
            {
                $"Bind image format={Format} {Width}x{Height} offset=0 " +
                    $"levels={Levels.Count} layers={Layers}",
                $"Map offset=0 end={Stride * Layers}",
                $"Bind offset=0 bytes={Stride * Layers}"
            };
            var Reads = new List<string>
            {
                $"Map offset=0 end={ReadBytes}",
                $"Bind offset=0 bytes={ReadBytes}"
            };
            int Offset = 0;
            for (int I = 0; I < Levels.Count; ++I)
            {
                var (W, H, X, Y) = Levels[I];
                string Layout = $"format={Raw} width={X} height={Y} " +
                    $"pitch={X * Bytes}";
                for (int Layer = 0; Layer < Layers; ++Layer)
                {
                    string Part = $"ETC transfer mip={I} " +
                        $"layerOffset={Layer * Stride} bufferOffset=";
                    Uploads.Add(Part + Offset);
                    Uploads.Add(Api + " image upload " + Layout);
                    Uploads.Add(Event);
                    Uploads.Add($"ETC decode format={Format} mip={I} " +
                        $"blocks={X}x{Y} offset=0,0");
                    Uploads.Add($"Blit from={Raw} to={Format} filter=0 " +
                        $"size={W}x{H}");
                    Uploads.Add(Api + " blit vertices=3 " + Normal);
                    Uploads.Add(Event);
                    Reads.Add(Part + "0");
                    Reads.Add(Api + " image read " + Layout);
                    Reads.Add(Event);
                    Offset += X * Y * Bytes;
                }
            }
            string Filter = "Bind image |Bind offset=|Map offset=|" +
                "Dedicated (?:image|buffer) |ETC |Blit from=|" +
                Api + "( blit | image |_QUERY_EVENT )";
            Check(Node["Result"].InnerText == "OK" &&
                Sequence(Filter, Uploads.Concat(Reads)),
                "Missing compressed mip upload, decode or layer readback.");
        }

        private void CheckEtc()
        {
            var Token = Regex.Match(Name, @"\.((?:etc2|eac)_\w+)_block[._]");
            var (Format, Raw, Bytes) = EtcLayout(Token.Groups[1].Value);
            if (Starts("pipeline.monolithic."))
            {
                // The sampling factories vary the mip range, face count and
                // descriptor type, but must decode the selected block format.
                var Bind = Name.Contains(".sampling_type.separate.") ?
                    @"Graphics image t\d+ format=" + Format + " storage=0" :
                    @"Sample slot=\d+ format=" + Format;
                int Decoded = Count($"ETC decode format={Format} mip=");
                var Decode = $"Blit from={Raw} to={Format} filter=0 ";
                Check(Decoded > 0 && Blits >= Decoded &&
                    Count(Decode) == Decoded && ImageUploads >= Decoded &&
                    Line(Bind) && Draws > 0 &&
                    ImageReads > 0 && Completions > 0,
                    "Missing compressed image decode, sampling or readback.");
                return;
            }
            bool Npot = Name.Contains("_npot");
            int Width = Npot ? 51 : 128;
            int Height = Npot ? 65 : 64;
            int Mips = Npot ? 7 : 8;
            var Expected = new List<string> { Event };
            for (int I = 0; I < Mips; ++I)
            {
                int W = Math.Max(1, Width >> I);
                int H = Math.Max(1, Height >> I);
                int X = (W + 3) >> 2;
                int Y = (H + 3) >> 2;
                Expected.AddRange(new[] {
                    $"{Api} image upload format={Raw} width={X} height={Y} " +
                        $"pitch={X * Bytes}", Event,
                    $"ETC decode format={Format} mip={I} blocks={X}x{Y} offset=0,0",
                    $"Blit from={Raw} to={Format} filter=0 size={W}x{H}",
                    Api + " blit vertices=3 " + Normal, Event });
            }
            Expected.AddRange(new[] { "Sample slot=0 format=" + Format,
                Api +
                    " draw vertices=6 instances=1 depth=0 indexed=1 discard=0",
                        Event,
                $"{Api} image read format=37 width={Width} height={Height} " +
                    $"pitch={Width * 4}", Event });
            Check(Sequence("ETC decode |Blit from=|Sample slot=|" +
                Api + "( draw | blit | image |_QUERY_EVENT )", Expected) &&
                ImageReads == 1 && Draws == 1 && Blits == Mips &&
                ImageUploads == Mips && Samples == 1 &&
                    Completions == 2 * Mips + 3,
                "Missing ETC block transfer, decode, sampling or readback.");
        }
    }
}
