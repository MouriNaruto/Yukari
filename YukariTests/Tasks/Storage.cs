// SPDX-License-Identifier: MIT

using System;
using System.Linq;
using System.Text.RegularExpressions;
using System.Xml;
using static Yukari.Tests.Files;

namespace Yukari.Tests
{
    internal sealed partial class Evidence
    {
        private int StorageFormat() => Regex.Replace(Leaf,
            "(_constant|_single_layer(_linear)?|_minalign(_uniform)?)$",
            "") switch
        {
            "r8g8b8a8_uint" => 41, "r8g8b8a8_sint" => 42,
            "r8g8b8a8_unorm" => 37, "r8g8b8a8_snorm" => 38,
            "a2b10g10r10_unorm_pack32" => 64,
            "r16g16b16a16_sfloat" => 97, "r16g16b16a16_uint" => 95,
            "r16g16b16a16_sint" => 96,
            "r32_uint" => 98, "r32_sint" => 99, "r32_sfloat" => 100,
            "r32g32_uint" => 101, "r32g32_sint" => 102, "r32g32_sfloat" => 103,
            "r32g32b32a32_uint" => 107, "r32g32b32a32_sint" => 108,
            "r32g32b32a32_sfloat" => 109,
            _ => 0
        };

        private static int Unit(int Format) => Format switch
        {
            107 or 108 or 109 => 16,
            95 or 96 or 97 or 101 or 102 or 103 => 8,
            _ => 4
        };

        private void CheckIntegerClear(int Format)
        {
            bool Volume = Name.Contains(".3d.");
            int Planes = Volume ? 35 : 9;
            var Clears = All("Integer clear format=" + Format +
                @" level=(\d+) bits=[0-9A-F]{8}" + End);
            Check(Clears.Count == 9 && Draws == Planes &&
                ImageReads == Planes &&
                Completions >= Planes, "Missing exact integer clear path.");
            for (int I = 0; I < 9; ++I)
            {
                int Size = 256 >> I;
                int Depth = Volume ? Math.Max(1, 16 >> I) : 1;
                for (int Z = 0; Z < Depth; ++Z)
                {
                    string Slice = Volume ? " slice=" + Z : "";
                    Check(Number(Clears[I], 1) == I &&
                        Line($"{Api} image read " +
                        $"format={Format} width={Size} height={Size} " +
                        $"pitch={Size * Unit(Format)}" + Slice),
                        "Missing integer mip clear or readback.");
                }
            }
        }

        private void CheckPlanes(int Format)
        {
            int Shape = ViewType(Name.Split('.')[4]);
            int Total = new[] { 1, 1, 8, 6, 8, 8, 12 }[Shape];
            bool Layer = Is("_single_layer(_linear)?$");
            bool Load = Name.Contains(".load_store.");
            int Steps = Layer ? Total : 1;
            int Planes = Total / Steps;
            int Layers = Shape == 2 ? 1 : Planes;
            int Height = Shape == 0 || Shape == 4 ? 1 : 64;
            int Pitch = 64 * Unit(Format);
            int Stride = Height * Pitch;
            if (Layer)
            {
                Shape = Height == 1 ? 0 : 1;
            }
            var Size =
                $@"format={Format} width=64 height={Height} pitch={Pitch}\b";
            int Y = Shape == 4 ? Planes : Height;
            int Z = Shape == 4 ? 1 : Planes;
            Check(StorageReads == Steps &&
                Count(Work + $"64,{Y},{Z} passes=1 batch=0" + End) == Steps &&
                Count(Readback + Planes * Stride + End) == Steps &&
                Count(Api + " image upload " + Size) >= Total &&
                Count(Api + " image read " + Size) >= Total * 2 &&
                (!Load || Line($"DXBC (gs|vs|cs)_{Model} words=t0")),
                "Missing typed image range, source or readback.");
            for (int N = 0; N < Steps; ++N)
            {
                var View =
                    $"Compute image view type={Shape} first={N} layers={Layers} " +
                    $"base=0 planes={Planes} stride={Stride} read=";
                Check(Count(View + 1 + End) == (Load ? 2 : 1) &&
                    Count(View + 0 + End) == 1,
                        "Missing image view, stride or publication.");
            }
        }

        private void CheckAtomicView(int Format)
        {
            string Kind = Name.Split('.')[4];
            int View = ViewType(Kind);
            int Width = View == 2 ? 48 : 64;
            int Height = Kind.StartsWith("1d") ? 1 : Width;
            int Layers = new[] { 1, 1, 1, 6, 8, 8, 12 }[View];
            int Planes = View == 2 ? 8 : Layers;
            int X = Width * 5;
            int Y = View == 4 ? Planes : Height;
            int Z = View == 4 ? 1 : Planes;
            int Passes = Leaf.EndsWith("_intermediate_values") ? 2 : 1;
            Check(Batches > 0 && Line(Work +
                $"{X},{Y},{Z} passes={Passes} batch=128"),
                "Missing atomic grid, batches or passes.");
            for (int I = 0; I < Passes; ++I)
            {
                if (I > 0)
                {
                    Width = X;
                    if (View == 3 || View == 6)
                    {
                        Height = X;
                    }
                }
                int Pitch = Width * 4;
                var Views =
                    $"Compute image view type={View} first=0 layers={Layers} " +
                    $"base=0 planes={Planes} stride={Pitch * Height} read=";
                Check(Line(Views + 0) && Line(Views + 1) &&
                    Count($"{Api} image upload format={Format} width={Width} " +
                        $@"height={Height} pitch={Pitch}\b") >= Planes,
                    "Missing atomic image extent, plane or publication.");
            }
        }

        private void CheckExchange(bool Read)
        {
            // The exchange result ID is local to its own SPIR-V module.
            var Source =
                Node.SelectNodes(".//SpirVAssemblySource").Cast<XmlNode>()
                .Select(Item => Item.InnerText).Single(Item =>
                    Regex.IsMatch(Item, @"\bOpAtomicExchange\b"));
            var Ops = Regex.Matches(Source,
                @"(?m)^(%\d+) = OpAtomicExchange %\d+ (%\d+) %\d+ %\d+ %\d+\r?$");
            Check(Ops.Count == 1 && Regex.IsMatch(Source, "(?m)^" +
                Ops[0].Groups[2].Value +
                " = OpImageTexelPointer ") && Regex.IsMatch(Source,
                    @"OpTypeImage %\d+ Buffer 0 0 0 2 R32u?i\b"),
                        "Missing exchange.");
            bool Used = Regex.Matches(Source, Ops[0].Groups[1].Value +
                @"\b").Count > 1;
            if (!Leaf.EndsWith("_end_result"))
            {
                Check(Used && Read,
                    "Missing observed exchange old value or SRV.");
                return;
            }
            var Path = "Compute output set=0 binding=0 bytes=256" + Then +
                Work + "320,1,1 passes=1 batch=128" + Then;
            for (int First = 0; First < 320; First += 128)
            {
                int Size = Math.Min(128, 320 - First);
                Path += $"Ordered batch origin={First},0,0 groups={Size}" +
                    Then;
                if (Points)
                {
                    for (int Skip = 0; Skip < Size; Skip += 96)
                    {
                        int Sent = Math.Min(97, Size - Skip);
                        Path += DrawGrid("1,1,1", 1, Sent, true, Skip,
                            Sent == 97 ? 1 : 0) + Then;
                    }
                }
                else
                {
                    Path += Direct + Then + Event + Then;
                }
                Path += Readback + 256 + Then;
            }
            Check(!Used && Submitted == 1 && Batches == 3 &&
                StorageReads == 3 &&
                Line(Path + Submit + 1),
                    "Unverified exchange result, stores or batches.");
        }

        private void CheckImage(int Format, bool Atomic, bool Typed)
        {
            if (Format == 0)
            {
                Format = Is(@"\.r32i(_|$)") ? 99 : 98;
            }
            if (Name.Contains(".buffer."))
            {
                int Offset = Name.Contains("_minalign") ? 4 : 0;
                int Bytes = 64 * Unit(Format);
                var Range = $"format={Format} offset={Offset} bytes={Bytes}";
                const string Texel = "Compute storage texel ";
                bool Read = Line(Texel + Range + " write=0");
                if (Atomic && Name.Contains(".exchange.buffer."))
                {
                    CheckExchange(Read);
                }
                else
                {
                    Check(!Atomic || Read, "Missing atomic texel input.");
                }
                if (Typed)
                {
                    Check(StorageReads == 1 && Line(Work +
                        "64,1,1 passes=1 batch=0") &&
                        Line(Readback + Bytes),
                            "Missing typed texel dispatch or output.");
                }
                if (Name.Contains(".load_store."))
                {
                    Check(Name.EndsWith("_uniform") ?
                        Line("Compute uniform texel t24 " + Range) &&
                            Line(
                                $"DXBC (cs|vs|gs)_{Model} texture=t24 dimension=1") :
                        Read && (!Typed ||
                            Line($"DXBC (gs|vs|cs)_{Model} words=t0")),
                        "Missing typed texel input.");
                }
                Check(Line(Texel + Range + " write=1") && (!Atomic ||
                    (Batches > 0 &&
                    (!Leaf.EndsWith("_intermediate_values") ||
                        Line(Texel +
                            $"format={Format} offset=0 bytes=1280 write=1")))),
                    "Missing typed texel output.");
                return;
            }
            if (Typed && (Name.Contains(".load_store.") ||
                Name.Contains(".cube_array.") ||
                Format is 38 or 41 or 42 or 64 or 95 or 96 or 97 or
                    101 or 102 or 103))
            {
                CheckPlanes(Format);
            }
            if (Format is 41 or 42 or 95 or 96 or 98 or 99 or 101 or 102 or 107 or 108)
            {
                Check(Has(@"Compute integer image extent=[1-9]\d*,[1-9]\d* "),
                    "Missing integer image extent.");
            }
            Check(Has($"{Api} image read format={Format} ") &&
                Has($"{Api} image upload format={Format} ") &&
                (!Typed || Line(@"Compute image view [^\r\n]+ read=0")),
                "Missing typed image transfer or atomic output.");
            if (Atomic)
            {
                CheckAtomicView(Format);
            }
        }
    }
}
