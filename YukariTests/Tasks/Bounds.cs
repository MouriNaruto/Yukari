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
        private string DrawGrid(string Grid, int Vertices, int Emitted,
            bool Geometry, int Skip = 0, int More = 0)
        {
            var Draw = $"DrawInstanced groups={Grid} expected={Vertices} " +
                $"VSInvocations={Vertices} PSInvocations={Pixels * Emitted} draws=1" +
                Then + Event;
            return Geometry ? Draw + Then +
                $"{Api} scatter GSInvocations={Vertices} " +
                $"points={Emitted} skip={Skip} more={More}" : Draw;
        }

        private void SingleGrid(
            int Width,
            int Height,
            int Emitted,
            int Bytes,
            int Phases = 0,
            int Batch = 0,
            bool DirectVertex = false,
            bool Packed = false,
            string Local = "1,1,1")
        {
            string Grid = $"{Width},{Height},1";
            int Runs = 1;
            string Stage = DirectVertex ? Profile : Worker;
            string Scatter = Points ? " scatter=" + (DirectVertex ? 0 : 1) : "";
            string Path =
                $"DXBC {Stage} grid=b0 bytes={(Points ? 512 : 464)} " +
                "writable=444 used=1" + End + Any + Prefix +
                $"Compute profile={Profile} verified local={Local} storage=1" +
                Scatter + $" phases={Phases}" + End + Any + Prefix +
                Work + $"{Grid} passes=1 batch={Batch}" + Next + Any + Prefix;
            if (Points)
            {
                Check(DirectVertex ||
                    Has($"Graphics profile={Stage} verified "),
                    "Missing scatter shader.");
                // A single worker can emit at most 96 payload points per
                // draw. Each continuation has one additional marker point.
                int Skip = 0;
                if (Packed && Width == 1 && Height == 1)
                {
                    while (Emitted - Skip > 96)
                    {
                        Path += DrawGrid(Grid, 1, 97, true, Skip, 1) + Then;
                        Skip += 96;
                        ++Runs;
                    }
                }
                Path += DrawGrid(
                    Grid,
                    Width * Height,
                    Emitted - Skip,
                    !DirectVertex,
                    Skip);
            }
            else
            {
                Path += $"Dispatch groups={Grid} first=0 logical={Width} " +
                    "plane=0/1 planes=1 stripes=1" + Then;
                if (Packed)
                {
                    Path += "D3D11 packed GPU conversion lanes=2" + Then;
                }
                Path += Event;
            }
            Check(StorageReads == 1 && StorageShaders == 1 && Calls == Runs &&
                Submitted == 1 && Line(Path + Then + Readback + Bytes + Then +
                    Submit + 1),
                "Incorrect dispatch metadata, native work or readback.");
        }

        private void CheckBounds()
        {
            var Bounds = Node.SelectNodes("Text").Cast<XmlNode>()
                .Select(Item => Regex.Match(Item.InnerText,
                    @"^((?:in|out)(?:BufferAllocSize|BufferMaxAccessRange|Index)) = (\d+)$"))
                .Where(Item => Item.Success).ToDictionary(Item =>
                    Item.Groups[1].Value,
                    Item => Number(Item, 2));
            Check(Bounds.Count == 6, "Incomplete QPA buffer bounds.");
            bool Member = Name.Contains(".vec4_member_copy.");
            bool Texel = Name.Contains(".texel_copy.");
            bool Write = Name.Contains(".oob_storage_write");
            bool Raw = Name.Contains(".oob_storage_read");
            bool Outside = Name.Contains(".out_of_alloc.");
            bool Packed = Name.Contains(".a2b10g10r10_unorm_pack32.");
            int Full = Member ? 16 : 64;
            int Index = Outside ? (Member ? 3 : 127) : 0;
            int Range = Member ? 8 : 16;
            if (!Outside)
            {
                var Match = Regex.Match(Name, @"\.range_(\d+)_(byte|texel)s?$");
                Check(Match.Success, "Unknown buffer access range.");
                Range = Number(Match, 1) * (Texel ? (Packed ? 4 : 16) : 1);
            }
            int Size = Write ? Full : Range;
            int Target = Write ? Range : Full;
            int Bytes = Math.Max(4, Target);
            if (Outside && Member && (Raw || Write))
            {
                Check(Line("Buffer requirements bytes=8 binding=16" + Then +
                    @"Native allocation bytes=16 reserved=65536 total=\d+ type=1" +
                    Then + "Map offset=0 end=16" + Then +
                        "Bind offset=0 bytes=8"),
                    "Missing storage padding or logical size.");
            }
            Check(Bounds["inBufferMaxAccessRange"] == Size &&
                Bounds["outBufferMaxAccessRange"] == Target &&
                Bounds["inBufferAllocSize"] >= Size &&
                    Bounds["outBufferAllocSize"] >= Target &&
                Bounds["inIndex"] == (Write ? 0 : Index) &&
                    Bounds["outIndex"] == (Write ? Index : 0) &&
                (!Outside || (Bounds["inBufferAllocSize"] == (Raw ? (Size +
                    15) & -16 : Size) &&
                    Bounds["outBufferAllocSize"] == (Texel ? Target : (Target +
                        15) & -16))),
                "Mismatched QPA allocation, descriptor range or index.");
            Check(Line("vkGetPhysicalDeviceFeatures robustBufferAccess=1") &&
                Line("Device robustBufferAccess=1" + End + Any + Prefix +
                    "Robust uniform range=8 words=2") &&
                Line($"DXBC {Worker} uniform=b[12] bytes=16") &&
                Line("Compute output set=0 binding=1 bytes=" + Bytes) &&
                Count("Storage discard pass=0 writable=0" +
                    End) == (Target < 4 ? 1 : 0),
                "Missing robustness, offset block or output bounds.");
            if (Texel)
            {
                int Format = Packed ? 64 :
                    Name.Contains(".r32g32b32a32_uint.") ? 107 :
                    Name.Contains(".r32g32b32a32_sint.") ? 108 : 109;
                string View = $"format={Format} offset=0 bytes=";
                string Read = Raw ? $"storage texel {View}{Size} write=0" :
                    $"uniform texel t24 {View}{Size}";
                Check(Line("Compute " + Read) && Line("DXBC " + Worker +
                    (Raw ? " words=t0" : " texture=t24 dimension=1")) &&
                    Line($"Compute storage texel {View}{Target} write=1"),
                    "Incorrect robust texel buffer format, slot or range.");
            }
            else
            {
                string Read = Raw ?
                    $"storage range={Size} words={Size / 4} write=0" :
                    $"uniform range={Size} words={Size / 4}";
                Check(Count("Robust " + Read + End) == (!Raw && Size == 8 ? 2 :
                    1) &&
                    Line(
                        $"Robust storage range={Target} words={Target / 4} write=1") &&
                    (Raw ? Line($"DXBC {Worker} words=t0") :
                        Count($"DXBC {Worker} uniform=b[12] bytes=") == 2),
                    "Incorrect robust uniform or storage buffer range.");
            }
            SingleGrid(32, 32, Write && Outside ? 0 : Target / 4 * 1024, Bytes);
        }

        private void CheckDescriptorLimit()
        {
            string Kind = Regex.Replace(Leaf, @"_\d+$", "");
            int Total =
                int.Parse(Leaf.Split('_').Last()) - (Kind == "storage_buffers" ?
                    1 : 0);
            int Type = Kind switch
            {
                "samplers" => 1,
                "sampled_images" => 2,
                "storage_images" => 3,
                "uniform_buffers" => 6,
                "storage_buffers" => 7,
                _ =>
                    throw new InvalidOperationException(
                        "Unexpected descriptor class.")
            };
            string Resource = Type <= 2 ? "texture=t24 dimension=4" :
                Type == 6 ? "uniform=b1 bytes=16" : "words=t0";
            Check(Line($"DXBC {Worker} {Resource}") &&
                (Type != 1 || Line($"DXBC {Worker} sampler=s0")) &&
                Line(
                    $"Descriptor layout bindings={Total} slots={Total} last={Total - 1}") &&
                Line(
                    $"SM4 descriptor set=0 binding={Total - 1} element=0 type={Type}") &&
                Line("Compute output set=1 binding=0 bytes=16"),
                "Missing descriptor layout, last input or result buffer.");
            SingleGrid(1, 1, 4, 16);
        }
    }
}
