// SPDX-License-Identifier: MIT

using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.RegularExpressions;
using System.Xml;
using static Yukari.Tests.Files;

namespace Yukari.Tests
{
    internal sealed partial class Evidence
    {
        private static int ViewType(string Kind) => Kind switch
        {
            "1d" => 0, "2d" => 1, "3d" => 2, "cube" => 3,
            "1d_array" => 4, "2d_array" => 5, "cube_array" => 6,
            "buffer" => int.MaxValue,
            _ => throw new InvalidOperationException("Unknown image type: " +
                Kind)
        };

        private void CheckViews()
        {
            bool Array = Name.Contains(".descriptor_array.");
            int Sets = Is(@"\.multiple_(discontiguous_)?descriptor_sets\.") ?
                2 : 1;
            int Each = Name.Contains(".single_descriptor.") ? 1 : 2;
            int Total = Sets * Each;
            bool Separate = Is(@"\.sampler_(im)?mutable\.compute\.");
            int Images = Separate ? Sets : Total;
            int Immutable = Name.Contains("_immutable.compute.") ? 1 : 0;
            Check(!Array || Line("SM4 descriptor array elements=" + Total),
                "Missing compute descriptor array.");
            SingleGrid(4, 1, 16, 64);
            int Type = Separate ? 0 : Name.Contains(".storage_image.") ? 3 :
                Name.Contains(".uniform_texel_buffer.") ? 4 :
                Name.Contains(".storage_texel_buffer.") ? 5 : 1;
            for (int I = 0; I < Sets; ++I)
            {
                int Set = I != 0 &&
                    Name.Contains(".multiple_discontiguous_descriptor_sets.") ?
                        2 : I;
                int First = Set == 0 ? 1 : 0;
                string Pair = $"SM4 descriptor set={Set} binding=";
                bool Gap = Name.Contains(
                    ".multiple_discontiguous_descriptors.");
                if (Separate)
                {
                    // The sparse layout puts the image between the samplers.
                    int Image = Gap ? First + 1 : First;
                    Check(Line(Pair + Image + " element=0 type=2"),
                        "Missing independent image descriptor.");
                    if (!Gap)
                    {
                        ++First;
                    }
                }
                int[] Bindings =
                    Name.Contains(".multiple_arbitrary_descriptors.") ?
                    new[] { 32766, 65534 } :
                    new[] { First, First + (Gap ? 2 : Array ? 0 : 1) };
                for (int N = 0; N < Each; ++N)
                {
                    Check(Line(Pair + Bindings[N] +
                        $" element={(Array ? N : 0)} type={Type}"),
                        "Missing descriptor set, sparse binding or element.");
                }
            }
            if (Leaf.StartsWith("offset_"))
            {
                int Offset = Leaf == "offset_zero" ? 0 : 4;
                string Range = $"format=37 offset={Offset} bytes=256";
                if (Type == 5)
                {
                    Check(Count("Compute storage texel " + Range + " write=0" +
                        End) == Total,
                        "Missing storage texel views.");
                    return;
                }
                for (int Slot = 24; Slot < 24 + Total; ++Slot)
                {
                    Check(Line($"Compute uniform texel t{Slot} {Range}") &&
                        Line($"DXBC {Worker} texture=t{Slot} dimension=1"),
                        "Missing uniform texel SRV or range.");
                }
                return;
            }
            string Kind = Regex.Replace(Leaf, "_base_(mip|slice)$", "");
            int View = ViewType(Kind);
            int Dimension = new[] { 2, 4, 8, 9, 3, 5, 10 }[View];
            int Mip = Leaf.EndsWith("_base_mip") ? 1 : 0;
            int Faces = View == 3 || View == 6 ? 6 : 1;
            int Start = Leaf.EndsWith("_base_slice") ? Faces : 0;
            int Layers = Kind.EndsWith("_array") ? 2 * Faces - Start : Faces;
            string Slice = $"type={View} first={Start} layers={Layers}";
            if (Type == 3)
            {
                int Width = 64 >> Mip;
                int Planes = View == 2 ? Width : Layers;
                int Height = Kind.StartsWith("1d") ? 1 : Width;
                Check(Count(
                    $"Compute image view {Slice} base={Mip} planes={Planes} " +
                    @"stride=[1-9]\d* read=1" + End) == Total &&
                    Count(
                        $"{Api} image read format=37 width={Width} height={Height} " +
                        $@"pitch={Width * 4}\b") == Total * Planes &&
                    Has($"Compute inputs={Total} "),
                        "Missing storage subresources.");
                return;
            }
            Check(View == 1 || View == 2 ||
                Count($"SM4 sample copy {Slice} base={Mip} levels=1" +
                    End) == Images,
                "Missing native layer snapshot.");
            for (int N = 0; N < Images; ++N)
            {
                int Index = Array && !Separate ? N % 2 : 0;
                Check(Line(
                    $"DXBC {Worker} texture=t{N + 24} dimension={Dimension}") &&
                    Line(
                        $"Compute sample t{N + 24} format=37 base={Mip} levels=1 " +
                        $"element={Index} {Slice}"),
                            "Incorrect texture, slot, layer or mip.");
            }
            for (int N = 0; N < Total; ++N)
            {
                Check(Line($"DXBC {Worker} sampler=s{N}") &&
                    Line(
                        $"Compute sampler s{N} immutable={Immutable} element={(Array ? N % 2 : 0)}"),
                    "Incorrect compute sampler state or array element.");
            }
        }

        private void CheckLookups()
        {
            var Source =
                Node.SelectNodes(".//ComputeShader/ShaderSource").Cast<XmlNode>(
                    )
                .Single().InnerText;
            var Base = Regex.Match(Source,
                @"const highp int indexBase = (\d+);");
            var Lookups = Regex.Matches(Source,
                @"texture\(texSampler\[(indexBase \+ )?(-?\d+)\], coords\)");
            Check(Lookups.Count == 4 && Source.Contains("texSampler[8];"),
                "Unexpected integer sampler array or lookup count.");
            var Elements = new HashSet<int>();
            foreach (Match Call in Lookups)
            {
                int Element = Number(Call, 2);
                if (Call.Groups[1].Success)
                {
                    Element += Number(Base, 1);
                }
                Check(Element >= 0 && Element < 8, "Unexpected sampler index.");
                Elements.Add(Element);
            }
            int Total = Elements.Count;
            string Mask = "0x" + ((1 << Total) - 1).ToString("X");
            int Format = Name.Contains(".isampler") ? 42 : 41;
            int View = ViewType(Leaf.Substring(8).Replace("array", "_array"));
            int Dim = new[] { 2, 4, 8, 5, 3, 5 }[View];
            int Layers = View == 3 ? 6 : 1;
            Check(StorageReads == 1 && Line("SM4 descriptor array elements=" +
                Total) &&
                Line("SM4 integer point sampling mask=" + Mask) &&
                Line($"DXBC {Worker} point states=t60") &&
                    Line("SM4 point states t60 mask=" + Mask) &&
                Has(Work + "64,1,1 passes=1 ") && Line(Readback + 4096) &&
                (!Points || Line(Api +
                    " scatter GSInvocations=64 points=1024 skip=0 more=0")),
                "Missing integer sampler state, execution or storage output.");
            for (int N = 0; N < Total; ++N)
            {
                int Slot = N + 24;
                var Sample =
                    Find(
                        $"Compute sample t{Slot} format={Format} base=0 levels=1 " +
                    $@"element=(\d+) type={View} first=0 layers={Layers}" +
                        End);
                int I = Number(Sample, 1);
                Check(Elements.Remove(I) &&
                    Line($"DXBC {Worker} texture=t{Slot} dimension={Dim}") &&
                    Line(
                        $"SM4 descriptor set=1 binding=0 element={I} type=1") &&
                    Line($"Compute sampler s{N} immutable=0 element={I}"),
                    "Missing lookup or mismatched texture and sampler.");
            }
        }

        private void CheckDimensions()
        {
            int View = ViewType(Name.Split('.')[3]);
            var Size =
                Leaf.Split('_').Last().Split('x').Select(int.Parse).ToArray();
            int X = Size[0];
            int Y = Size.Length < 2 || View == 4 ? 1 : Size[1];
            int Z = View == 4 ? Size[1] : Size.Length == 3 ? Size[2] : 1;
            Check(Line(
                $"Compute dimensions type={View} format=109 extent={X},{Y},{Z}") &&
                !Has("Compute (storage texel |image view )") &&
                Has("Compute output set=0 binding=1 bytes=12"),
                "Missing dimensions or unexpected data transfer.");
            SingleGrid(1, 1, 3, 12);
        }
    }
}
