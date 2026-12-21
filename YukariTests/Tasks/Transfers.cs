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
        private IEnumerable<string> Messages => Node.SelectNodes(".//Text")
            .Cast<XmlNode>().Select(Item => Item.InnerText);

        private void CheckTransfers()
        {
            var Transfers = All(@"Transfer (Copy|Fill|Update) source=\d+ " +
                @"destination=\d+ bytes=(\d+)");
            var Routes = All(@"Transfer path source=(visible|local|inline) " +
                @"destination=(visible|local) bytes=(\d+)");
            string Operation = Is(@"\.buffer_to_buffer.*\.") ? "Copy" :
                Name.Contains(".fill_buffer_") ? "Fill" :
                Name.Contains(".update_buffer_") ? "Update" : null;
            var Commands = Transfers.Cast<Match>()
                .Select(Item => Item.Groups[1].Value).ToArray();
            Check(Operation == null || Commands.Contains(Operation),
                "Missing " + Operation + " transfer.");
            long Sum(string Pattern) => All(Pattern).Cast<Match>()
                .Sum(Item => long.Parse(Item.Groups[1].Value));
            long Visible = Routes.Cast<Match>()
                .Where(Item => Item.Groups[2].Value == "visible")
                .Sum(Item => long.Parse(Item.Groups[3].Value));
            long Mirrors = Sum(@"Local mirror download offset=\d+ bytes=(\d+)");
            Check(Transfers.Count == Routes.Count && Completions >= Readbacks &&
                Visible + Mirrors == Sum(Api +
                    @" staging readback bytes=(\d+)") &&
                Copies >= Readbacks + Commands.Count(Item => Item == "Copy"),
                "Missing transfer route, completion or staging readback.");
            int Last = Text.LastIndexOf("[" + Api + "] " + Event,
                StringComparison.Ordinal);
            for (int I = 0; I < Transfers.Count; ++I)
            {
                int Start = Transfers[I].Index;
                var Route = Routes[I];
                var Source = Route.Groups[1].Value;
                bool Copy = Commands[I] == "Copy";
                Check(Start < Route.Index && Route.Index < Last &&
                    (I == 0 || Start > Routes[I - 1].Index) &&
                    Transfers[I].Groups[2].Value == Route.Groups[3].Value &&
                    Copy != (Source == "inline"), "Unverified transfer route.");
                var Body = Text.Substring(Start, Route.Index - Start);
                var Native = "[" + Api + "] " + Api;
                Check((Source == "local" || Body.Contains(Native +
                    " UpdateSubresource bytes=")) && (!Copy || Body.Contains(
                        Native + " CopySubresourceRegion bytes=")),
                    "Missing native upload or copy.");
            }
            if (Starts("memory.allocation.basic."))
            {
                var Limit = Regex.Match(Name, @"\.count_(\d+)$");
                int Allocations = Count("Native allocation bytes=");
                Check(Limit.Success && Allocations >= Number(Limit, 1) &&
                    Count("Free allocation bytes=") == Allocations,
                    "Missing native allocation or matching free.");
            }
            Check(!Starts("memory.mapping.") || Has("Map offset="),
                "Missing host mapping.");
            if (Name == "dEQP-VK.memory.mapping.suballocation.full.variable." +
                "implicit_unmap")
            {
                // The CTS probes the allocation size first, then frees each
                // of 128 whole mappings without an explicit unmap.
                var Maps = All(@"Map offset=0 end=([1-9]\d*)" + End);
                Check(Maps.Count == 128, "Incomplete mapping sequence.");
                var Size = Maps[0].Groups[1].Value;
                Check(Count("Map offset=0 end=" + Size + End) == 128 &&
                    Count("Implicit unmap offset=0 end=" + Size + End) == 128 &&
                    Count("Free allocation bytes=" + Size + " ") >= 128,
                    "Missing matching releases for implicit unmaps.");
            }
            if (Is(
                @"^dEQP-VK\.api\.(copy_and_blit\.core\.large_buffer_to_buffer\." +
                @"[12]gib_(host|device)_to_|fill_and_update_buffer\.large_buffer\." +
                "fill_[12]gib_)(host|device)(_offset|_non_dedicated|_suballocated)?$"))
            {
                CheckLargeTransfer();
            }
        }

        private void CheckLargeTransfer()
        {
            // Reject a CTS Pass for a transfer scaled down to a lower limit.
            bool Copy = Name.Contains(".large_buffer_to_buffer.");
            bool Offset = Name.EndsWith("_offset");
            long Bind = Name.EndsWith("_suballocated") ? 65536 : 0;
            long From = Offset ? 2048 : 0;
            long To = Offset ? 4096 : 0;
            long Bytes = Name.Contains("2gib_") ? (2L << 30) - 4096 : 1L << 30;
            long Size = To + Bytes + 4096;
            var Parts = new List<long>();
            string Plan =
                $"^Transfer size: {Bytes} bytes, source offset {From}, " +
                $@"destination offset {To}; checking ([1-9]\d*) sampled ranges " +
                $"and {(Offset ? 2 : 1)} untouched margins$";
            var Samples = Messages.Select(Item => Regex.Match(Item, Plan))
                .Single(Item => Item.Success);
            Check(Number(Samples, 1) >= Bytes / 1048576.0,
                "Insufficient large transfer samples.");
            foreach (var Item in Messages.Where(Value => Regex.IsMatch(Value,
                @"^(Source|Destination) buffer: \d+ bytes, memory type ")))
            {
                bool Input = Copy && Parts.Count == 0;
                long Length = Input && !Offset ? Bytes : Size;
                string Role = Input ? "Source" : "Destination";
                bool Host = Input ? Name.Contains("gib_host_to_") :
                    Is("host(_offset|_suballocated|_non_dedicated)?$");
                Check(Regex.IsMatch(Item, $"^{Role} buffer: {Length} bytes, " +
                    $@"memory type {(Host ? 1 : 0)} \([^)]+\), heap 0 " +
                    @"\(\d+ bytes\), (non-)?dedicated allocation of " +
                    $"{Length + Bind} bytes, bound at offset {Bind}$"),
                    "Unexpected allocation, binding or memory type.");
                Parts.Add(Length + Bind);
            }
            Check(Parts.Count == (Copy ? 2 : 1),
                "Missing large buffer allocation.");
            const int Step = 128 << 20;
            var Spans = All(@"Native part offset=(\d+) bytes=(\d+)" + End);
            int Index = 0;
            foreach (long Part in Parts)
            {
                for (long At = 0; At < Part; At += Step)
                {
                    Check(Index < Spans.Count && Number(Spans[Index],
                        1) == At &&
                        Number(Spans[Index], 2) == Math.Min(Step, Part - At),
                        "Incomplete backing for a large allocation.");
                    ++Index;
                }
            }
            From = Copy ? From + Bind : 0;
            To += Bind;
            string Operation = Copy ? "Copy" : "Fill";
            var Commands = All($"Transfer {Operation} source={From} " +
                $"destination={To} bytes={Bytes}" + End);
            Check(Commands.Count == 1 && Index == Spans.Count &&
                Completions > 0 && Copies > 0 && Readbacks > 0,
                "Missing large command or completion.");
            var Body = Text.Substring(Commands[0].Index);
            var Path = Regex.Match(Body, Prefix +
                @"Transfer path source=\w+ destination=\w+ bytes=" + Bytes +
                    End);
            Check(Path.Success, "Missing large transfer route.");
            Body = Body.Substring(0, Path.Index);
            if (!Copy)
            {
                Check(Regex.IsMatch(Body, Prefix + Api +
                    " UpdateSubresource bytes=4" + End) && Regex.Matches(Body,
                    Prefix + Api + " CopySubresourceRegion bytes=1048576" + End)
                    .Count >= Bytes / 1048576 - 2,
                        "Missing native fill payload.");
                return;
            }
            long Total = 0;
            foreach (Match Chunk in Regex.Matches(Body, Prefix + Api +
                @" CopySubresourceRegion bytes=(\d+)" + Next + Prefix +
                @"Copy part source=(\d+) destination=(\d+) bytes=\1" + End))
            {
                int Length = Number(Chunk, 1);
                Check(Number(Chunk, 2) == From + Total &&
                    Number(Chunk, 3) == To + Total && Length > 0 &&
                    Length <= Step - (From + Total) % Step &&
                    Length <= Step - (To + Total) % Step,
                    "Native copy skipped a range or crossed a segment.");
                Total += Length;
            }
            Check(Total == Bytes, "Incomplete native copy.");
        }

        private void CheckStorageArray()
        {
            CheckCompute = true;
            bool Texels = Name.EndsWith("storage_texel_buffer_array2");
            int[] Elements = { 0, 1, 2, 3, 0, 1, 2, 3, 4, 1, 2, 3 };
            var Views = All(@"Compute storage texel format=100 offset=(\d+) " +
                "bytes=4 write=0" + End);
            Check(StorageShaders == 1 && StorageReads == 1 &&
                Dispatches + VertexDispatches == 1 &&
                Has("Compute inputs=12 push=0 aliases=0 ") &&
                Has("Compute submit complete dispatches=1") && Line(Readback +
                    4) &&
                (!Texels || Views.Count == Elements.Length),
                "Missing twelve-element descriptor copy.");
            for (int I = 0; I < Elements.Length; ++I)
            {
                Check(Line($"DXBC {Profile} words=t{I}") && (Texels ?
                    Number(Views[I], 1) == 256 * Elements[I] :
                    Line("Compute color image extent=64,64 bytes=16384 slot=" +
                        (I + 1))), "Missing SRV or incorrect storage element.");
            }
        }
    }
}
