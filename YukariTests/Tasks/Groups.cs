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
        private static string Synchronization(string Plan)
        {
            var Counts = Plan.Split(' ');
            return $"sharedAtomics={Counts[0]} bufferAtomics={Counts[1]} " +
                $"imageAtomics={Counts[2]} barriers={Counts[3]} storageFence={Counts[4]}";
        }

        private void CheckAtomicOutputs(bool Glsl, bool Load)
        {
            // GLSL: executor output plus the atomic test's 145-word block.
            // createOpAtomicGroup uses 65535 elements for ordinary loads.
            // Only the separate return-value group uses 1024 elements.
            int Groups = Glsl ? 32 : Load ? 65535 : 1024;
            int Bytes = Glsl || Load || Leaf == "compex" ? Groups * 4 : 4;
            int Other = Glsl ? 145 * 4 : Groups * 4;
            string First = "set=0 binding=1 bytes=" + Bytes;
            string Second = (Glsl ? "set=1 binding=0" : Load ?
                "set=0 binding=0" : "set=0 binding=2") + " bytes=" + Other;
            bool Reversed = Line("Compute UAV u0 " + Second);
            Check(Calls == 1 && StorageReads == 1 &&
                Line("Compute UAV u0 " + (Reversed ? Second : First)) &&
                Line("Compute UAV u1 " + (Reversed ? First : Second)) &&
                Line(Work + Groups + ",1,1 passes=1 batch=0" + Then +
                    "D3D11 native UAVs=2" + Then +
                    $"Dispatch groups={Groups},1,1 first=0 logical={Groups} " +
                    "plane=0/1 planes=1 stripes=1" + Then + Event + Then +
                    Readback + (Reversed ? Other : Bytes) + Then +
                    "D3D11 additional UAV u1 readback bytes=" +
                    (Reversed ? Bytes : Other) + Then + Submit + 1),
                "Missing atomic outputs or returned values.");
        }

        private void CheckNativeGroup(
            string Plan,
            bool Pair,
            bool TwoOutputs,
            bool StoreOnly = false)
        {
            var Parts = Plan.Split(' ').Select(int.Parse).ToArray();
            int Views = Pair || TwoOutputs ? 2 : 1;
            var Code = All(@"DXBC cs_5_0 threads=(\d+,\d+,\d+) uavMask=" +
                ((1 << Views) - 1) + @" barriers=(\d+) interlocked=(\d+)" +
                    End);
            Check(!Points && Model == "5_0" && Code.Count == 1 &&
                Count("SM5 native " + Synchronization(Plan) + " uavs=" + Views +
                    End) == 1 &&
                Number(Code[0], 3) >= Parts[0] + Parts[1],
                "Missing native CS5 atomics or UAV reflection.");
            string Local = Code[0].Groups[1].Value;
            bool NoReads = StoreOnly && Number(Code[0], 2) == 0 &&
                Line(@"DXBC cs_5_0 storageLoads=0 storageStores=[1-9]\d*");
            Check((Parts[0] == 0 || Line(@"DXBC cs_5_0 shared=g\d+ bytes=4")) &&
                (Local == "1,1,1" || NoReads ||
                    Number(Code[0], 2) >= Parts[3]) &&
                Line(
                    $"Compute profile=cs_5_0 verified local={Local} storage=1 phases=0"),
                "Missing native shared memory, workgroup or barriers.");
            int Total = Dispatches;
            if (Name.Contains(".gen_in_compute.") ||
                Name.Contains(".basic.ssbo_cmd_barrier_"))
            {
                --Total;
            }
            Check(Total >= 0 && Count("D3D11 native UAVs=" + Views + Then +
                @"Dispatch groups=\d+,\d+,\d+ [^\r\n]+" + Then + Event + Then +
                Readback + @"[1-9]\d*" + End) == Total &&
                Count("Compute UAV u0 ") == Total,
                "Missing native UAV binding, execution or readback.");
            Check(!Pair || (Total == 1 &&
                Line("Compute UAV u1 set=0 binding=0 bytes=4") &&
                Line(Readback + 4 + Then +
                    "D3D11 additional UAV u1 readback bytes=4")),
                "Missing simultaneous storage array outputs.");
        }

        private void CheckBank(int Words)
        {
            var Banks =
                All($@"DXBC {Worker} indexable=(x\d+) rows=1024 components=4" +
                    End);
            Check(Banks.Count == 1 &&
                Line($"DXBC {Worker} bank={Banks[0].Groups[1].Value} " +
                @"relativeMoves read=[1-9]\d* write=[1-9]\d*") &&
                Line(
                    $"SM4 shared registers=1024 words={Words} base={4096 - Words}"),
                "Missing shared bank, address range or indexed moves.");
        }

        private void CheckGroup(bool Native)
        {
            // Logical size, grid, barriers, bytes and words written per group.
            var (Local, Grid, Sync, Bytes, Stores) = Leaf switch
            {
                "shared_var_single_group" => ("3,2,5", "1,1,1", 1, 120, 30),
                "shared_var_multiple_groups" => ("3,4,1", "2,7,3", 1, 2016, 12),
                "shared_var_single_invocation" => ("1,1,1", "1,1,1", 1, 4, 1),
                "shared_var_multiple_invocations" => ("1,1,1", "2,5,4", 1, 160,
                    1),
                "branch_past_barrier" => ("128,1,1", "2,1,1", 1, 1024, 128),
                "barrier-in-loop-with-break" => ("16,1,1", "1,1,1", 1, 132, 1),
                "loops-breaks-returns" => ("100,1,1", "1,1,1", 0, 20, 200),
                "dead-barriers-in-loops" => ("1,1,1", "1,1,1", 6, 4, 1),
                "early-return-and-barrier" => ("1,1,1", "1,1,1", 1, 4, 1),
                "two-for-loops-with-barrier-function" => ("1,18,6", "1,6,2", 2,
                    40, 108),
                "unreachable-barrier-in-loops" => ("1,1,1", "3,1,1", 1, 16, 4),
                _ => ("16,4,2", "1,1,1", 1, 512, 128)
            };
            int Lanes = Local.Split(',').Select(int.Parse).Aggregate((A, B) =>
                A * B);
            var Dimensions = Grid.Split(',').Select(int.Parse).ToArray();
            int X = Dimensions[0], Y = Dimensions[1], Z = Dimensions[2];
            bool Fuzz = Starts("graphicsfuzz.");
            if (Native && Fuzz)
            {
                // Only workgroup memory was in scope. For multiple lanes,
                // require a physical sync unless the optimizer retained
                // stores but no storage reads, atomics or shared objects.
                Check(Sync > 0 && Line($"SM5 local barriers={Sync} shared=0") &&
                    !Has("DXBC cs_5_0 shared=") &&
                    Line($"DXBC cs_5_0 threads={Local} uavMask=1 " +
                        @"barriers=\d+ interlocked=0") &&
                    Line($"Compute UAV u0 set=0 binding=0 bytes={Bytes}") &&
                    Calls == 1 && Submitted == 1,
                    "Missing native local barrier scope, group or buffer.");
                CheckNativeGroup($"0 0 0 {Sync} 0", false, false, true);
            }
            else if (Native)
            {
                Check(Has($"DXBC cs_5_0 threads={Local} uavMask=1 ") &&
                    (Lanes == 1 || Line(@"DXBC cs_5_0 shared=g\d+ bytes=" +
                        Lanes * 4)),
                    "Incorrect physical group or shared memory size.");
            }
            else if (Fuzz)
            {
                var Schedule =
                    Leaf is "dead-barriers-in-loops" or "early-return-and-barrier" ?
                    $"single lane barriers={Sync}" :
                    $@"resumable states=[1-9]\d* barriers={Sync} lanes={Lanes}";
                string State = Leaf switch
                {
                    "loops-breaks-returns" => "values=0 packedRows=0 scratch=2",
                    "barrier-in-loop-with-break" =>
                        "values=3 packedRows=1 scratch=0",
                    "two-for-loops-with-barrier-function" =>
                        "values=4 packedRows=3 scratch=2",
                    _ => null
                };
                Check(Line("SM4 " + Schedule) && (State == null ||
                    (Line($"SM4 private {State} lanes={Lanes}") && (Sync == 0 ||
                        Line(
                            $@"DXBC {Worker} indexable=x\d+ rows={Lanes} components=4")))),
                    "Missing resumable control flow or private lane state.");
            }
            else
            {
                Check(Line(
                    $"SM4 shared allocation bytes={Lanes * 4} capacity=32768") &&
                    (Lanes > 1 || Has("SM4 workgroup phases lanes=1 ")),
                    "Missing shared allocation or scalar phases.");
                if (Lanes > 1)
                {
                    CheckBank(Lanes);
                }
            }
            if (!Native && (Fuzz || Lanes > 1))
            {
                Check(Line("SM4 ordered " + Synchronization($"0 0 0 {Sync} 0") +
                    $" lanes={Lanes} batch=0"),
                        "Missing ordered workgroup phases.");
            }
            string Scatter = Points ? " scatter=1" : "";
            string Path =
                $"Compute profile={Profile} verified local={Local} storage=1" +
                Scatter + " phases=" + (Native ? 0 : 1) + End + Any + Prefix +
                Work + Grid + " passes=1 batch=0" + Next;
            if (Points)
            {
                Check(Has($"Graphics profile={Worker} verified "),
                    "Missing geometry stage.");
                int Groups = X * Y * Z;
                for (int Skip = 0; Skip < Stores; Skip += 96)
                {
                    int Left = Stores - Skip;
                    Path += Any + Prefix + DrawGrid(Grid, Groups,
                        Groups * Math.Min(97, Left), true, Skip, Left > 96 ? 1 :
                            0) + Next;
                }
            }
            else
            {
                string Actual = Model == "5_0" ? Grid : $"{X},{Y * Z},1";
                Path += Any + Prefix +
                    $"Dispatch groups={Actual} first=0 logical={X} " +
                    $"plane=0/{Z} planes={Z} stripes=1" + Then + Event + Next;
            }
            int Replays = Native ? Count("SM5 alias replay ready local=" +
                Local + End) : 0;
            Check(StorageReads == 1 && Replays <= 1 &&
                StorageShaders == 1 + Replays &&
                Line(Path + Prefix + Readback + Bytes + Then + Submit + 1),
                "Incorrect workgroup execution, replay or readback.");
        }

        private int[] CheckFencePrograms(
            string[] Resources,
            int Side,
            bool Message,
            bool Native)
        {
            string Guard = Resources[1];
            int Lanes = Side * Side;
            string Local = $"{Side},{Side},1";
            int Images = Resources.Count(Item => Item == "image");
            int Shared = Resources.Count(Item => Item == "workgroup");
            int Barriers = Shared == 0 ? 0 : 1;
            int Outputs = Resources.Length - Shared;
            string Atomics = Guard == "buffer" ? "0 2 0" :
                Guard == "image" ? "0 0 2" : "2 0 0";
            string Plan = Synchronization(Atomics + $" {Barriers} " +
                (Outputs == 1 ? "0" : "1"));

            // Native UAVs and paired workers can both have a validated
            // serial program in reserve. Require the actual dispatch path.
            bool Paired = !Native && Outputs > 1;
            int Programs = Outputs > 1 ? 2 : 1;
            bool Retry = Model == "5_0" && Outputs == 1 && !Native;
            int Attempts = Programs + (Retry ? 1 : 0);
            string Shader = $"Compute profile={Profile} verified local=" +
                Local + " storage=1 " + (Points ? "scatter=1 " : "");
            // R32_UINT clears use a typed pixel shader of their own.
            int Clears = Images == 0 ? 0 : 1;
            int Streams = Points ? Programs : 0;
            Check(StorageShaders == Programs &&
                Count("SM5 shared atomics removed: GPU replay" + End) ==
                    (Retry ? 1 : 0) &&
                Count("Specialization id=0 bits=" + Side + End) ==
                    3 * Attempts &&
                Count("Specialization id=1 bits=8" + End) == Attempts &&
                Line(Shader + "phases=" + (Native || Paired ? 0 : 1)) &&
                VertexShaders == Clears && PixelShaders == Streams + Clears &&
                Count($"Graphics profile=ps_{Model} verified bindings=0" +
                    End) == Streams &&
                Count($"Graphics profile=ps_{Model} verified bindings=1" +
                    End) == Clears &&
                (!Points || Count($"Graphics profile={Worker} verified ") ==
                    Programs),
                "Missing fence specialization or reflected shader stages.");
            if (Native)
            {
                Check(Model == "5_0" && !Points && Images == 0 &&
                    Line($"SM5 native {Plan} uavs={Outputs}") &&
                    Line($"DXBC {Worker} threads={Local} " +
                        $"uavMask={(1 << Outputs) - 1} " +
                        $"barriers={2 + Barriers} interlocked=2") &&
                    Count($@"DXBC {Worker} shared=g\d+ bytes=" +
                        Lanes * 4 + End) == Shared &&
                    Count("SM5 alias replay ready local=" + Local + End) ==
                        Programs - 1 && (Programs == 1 ||
                            (Line(Shader + "phases=1") && Line("SM4 ordered " +
                                Plan + $" lanes={Lanes} batch=1"))),
                    "Missing native fence or atomic UAVs.");
            }
            else
            {
                Check(Line($"SM4 ordered {Plan} lanes={Lanes} batch=" +
                    (Paired ? 1 : 0)) && Line(Shader + "phases=1") &&
                    (!Paired || Line("Paired storage " + Plan)),
                    "Missing ordered fence program or storage partition.");
                if (!Paired)
                {
                    CheckBank(Lanes * 2);
                    Check(Line($@"DXBC {Worker} indexable=x\d+ rows={Lanes} " +
                        "components=4") && Line("SM4 private values=" +
                        (Message ? 5 : 4) + " packedRows=2 scratch=0 lanes=" +
                        Lanes),
                        "Missing private state across the shared barrier.");
                }
            }

            // Reflection orders buffers before images, not necessarily in
            // descriptor binding order. Check each binding before using that
            // order for masks and the number of writes to each output.
            var Slots = All(@"SM4 descriptor set=0 binding=([012]) " +
                @"element=0 type=([37])" + End).Cast<Match>().ToArray();
            var Order = Slots.Take(Outputs).Select(Item => Number(Item, 1))
                .ToArray();
            Check(Slots.Length == Outputs * Attempts &&
                Order.Distinct().Count() == Outputs &&
                Slots.Select((Item, Index) => Number(Item, 1) ==
                    Order[Index % Outputs] && Resources[Number(Item, 1)] ==
                    (Number(Item, 2) == 3 ? "image" : "buffer")).All(V => V),
                "Incorrect payload, guard or flag bindings.");
            return Order;
        }

        private void CheckFence()
        {
            var Parts = Name.Split('.');
            var Resources = new[] { Parts[10], Parts[12], "buffer" };
            bool Message = Parts[2] == "message_passing";
            bool Native = Has("D3D11 native UAVs=");
            int Side = Model == "5_0" ? 31 : 27;
            int Lanes = Side * Side;
            int Width = Side * 8;
            int Words = Width * Width;
            int Bytes = Words * 4;
            var Order = CheckFencePrograms(Resources, Side, Message, Native);
            int Outputs = Order.Length;
            int Passes = Native ? 1 : Outputs;
            bool Paired = Passes > 1;
            int Images = Resources.Count(Item => Item == "image");
            string Size = " bytes=" + Bytes;
            string Fill = "Transfer Fill source=0 destination=0" + Size;
            string Image = $" format=98 width={Width} height={Width} " +
                "pitch=" + Width * 4;
            string View = "Compute image view type=1 first=0 layers=1 " +
                $"base=0 planes=1 stride={Bytes} read=";
            string Clear = "Integer clear format=98 level=0 bits=00000000";
            string Triangle = Api + " draw vertices=3 " + Normal;
            // The barrier drains all preceding transfers, not each clear
            // individually. An image transition also drains the flag fill.
            string Last = Resources.Take(2).LastOrDefault(
                Item => Item != "workgroup");
            string Local = "Transfer path source=inline destination=local" +
                Size;
            int Fills = (Last == "buffer" ? 200 : 0) +
                (Images != 0 || Last == null ? 1 : 0);
            Check(Count(Local + Then + Event + End) == Fills &&
                Count(Clear + Then + Triangle + End) == 200 * Images &&
                Count(Triangle + Then + Event + End) ==
                    (Last == "image" ? 200 : 0) &&
                Count(Api + " image read" + Image + Then + Event + Then +
                    View + 1 + End) == 200 * Images &&
                Count(Api + " image upload" + Image + Then + Event + Then +
                    View + 0 + End) == 200 * Images,
                "Missing fence image clear, download or publication.");
            var Round = new List<string>();
            foreach (string Kind in Resources.Take(2))
            {
                if (Kind == "image")
                {
                    Round.Add("Clear format=98 mip=0 slice=4294967295 " +
                        $"aspect=1 rect=0,0,{Width}x{Width} draw=1");
                    Round.Add(Clear);
                    Round.Add(Triangle);
                }
                else if (Kind == "buffer")
                {
                    Round.Add(Fill);
                }
            }
            for (int I = 0; I < Outputs; ++I)
            {
                int Binding = Order[I];
                if (Native)
                {
                    Round.Add($"Compute UAV u{I} set=0 binding={Binding}" +
                        Size);
                }
                else if (Resources[Binding] == "image")
                {
                    Round.Add(Api + " image read" + Image);
                    Round.Add(View + 1);
                }
                else if (Binding != 2)
                {
                    Round.Add($"Storage input binding={Binding} offset=0 " +
                        "whole=0" + Size);
                }
            }
            if (Paired)
            {
                Round.Add($"Compute inputs={Outputs - 1} push=0 " +
                    $"aliases={Outputs - 1} lanes=1 scatter=" +
                    (Points ? 1 : 0));
            }
            string Output = $"Compute output set=0 binding={Order[0]}" + Size;
            string Grid = Work + $"8,8,1 passes={Passes} batch=0";
            Round.Add(Output);
            Round.Add(Grid);
            string Path = Output + Then + Grid;
            if (Native)
            {
                Path += Then + "D3D11 native UAVs=" + Outputs;
            }
            // A center invocation observes its own guard. In the device
            // domain the full grid is even and there are no such centers.
            bool Global = Parts[8] == "device" && Outputs == 3;
            int Published = Global ? Words / 2 : (Lanes + 1) / 2 * 64;
            for (int I = 0; I < Passes; ++I)
            {
                if (Paired)
                {
                    Path += Then + $"Compute replay pass={I} mask={1 << I}" +
                        Size;
                }
                int Written = Order[I] == 2 ? 0 : Order[I] == 0 && !Message ?
                    Published : Words;
                Path += Then + (Points ?
                    DrawGrid("8,8,1", Paired ? Words : 64, Written, true) :
                    "Dispatch groups=8,8,1 first=0 logical=8 " +
                    "plane=0/1 planes=1 stripes=1" + Then + Event);
                Path += Then + Readback + (Paired ? Bytes * 2 : Bytes);
            }
            if (Native)
            {
                for (int I = 1; I < Outputs; ++I)
                {
                    Path += Then + $"D3D11 additional UAV u{I} readback" + Size;
                }
            }
            if (Paired)
            {
                Path += Then + "Compute storage passes=" + Outputs;
                Round.Add("Compute storage passes=" + Outputs);
            }
            for (int I = 0; I < Images; ++I)
            {
                Round.Add(Api + " image upload" + Image);
                Round.Add(View + 0);
            }
            var Expected = new List<string> { Fill };
            for (int Batch = 0; Batch < 4; ++Batch)
            {
                for (int I = 0; I < 50; ++I)
                {
                    Expected.AddRange(Round);
                }
                if (Batch == 3)
                {
                    Expected.Add("Transfer Copy source=0 destination=0" + Size);
                    Expected.Add("Transfer path source=local " +
                        "destination=visible" + Size);
                }
                Expected.Add(Submit + 50);
            }
            string Copy = "Transfer path source=local destination=visible" +
                Size + Then + Api + " CopySubresourceRegion" + Size + Then +
                Event + Then + Api + " staging readback" + Size;
            Check(Node["Result"].InnerText == "Pass" &&
                !Messages.Any(Item => Item.StartsWith("Failed invocation: ",
                    StringComparison.Ordinal) || Item.StartsWith(
                        "Total Errors: ", StringComparison.Ordinal)),
                "Missing or inconsistent fence comparison result.");
            Check(Submitted == 200 && Calls == 200 * Passes &&
                StorageReads == Calls && Count(Path + End) == 200 &&
                Count(Local + End) == 1 + 200 * (Outputs - Images - 1) &&
                Sequence("Transfer (Fill |Copy |path source=local )|" +
                    "Clear format=|Integer clear |Storage input |Compute " +
                    "(inputs=|UAV |output |work |image view |" +
                    "storage passes=|submit )|" + Api +
                    " (image (read|upload) |draw vertices=)", Expected) &&
                Line(Copy + Then + Submit + 50),
                "Incomplete fence execution, publication or flag copy.");
        }

        private void CheckSubgroup()
        {
            const string Root = @"^dEQP-VK\.subgroups\.";
            bool Arithmetic = Is(Root +
                @"arithmetic\.compute\.subgroup((in|ex)clusive)?" +
                "(add|mul|min|max|and|or|xor)_(float|int|uint|bool|[iub]?vec[234])$");
            bool Builtin = Is(Root + @"builtin_var\.compute\." +
                "(subgroup(size|invocationid)_compute|subgroupid|numsubgroups)$");
            if (!Builtin && !Arithmetic && !Is(Root +
                @"basic\.compute\.subgroup" +
                "(barrier|elect|memorybarrier(buffer|image|shared)?)$")) { return; }
            CheckCompute = true;
            Check(Line("Subgroup width=32 stages=32 operations=5"),
                "Missing compute subgroup properties.");
            int Sites = Arithmetic ? 4 : Leaf.EndsWith("elect") ? 2 : 1;
            int Bytes = Builtin ? 33554432 : 8388608;
            Check(Node["Result"].InnerText == "OK" && StorageShaders == 7 &&
                Calls >= StorageReads && StorageReads >= 7 &&
                Count(Command + @" groups=[^\r\n]+" + Then + Event +
                    End) == Calls &&
                Count(Work + @"4,2,2 passes=[12] batch=\d+" + End) == 7,
                "Missing subgroup grid, completion or output.");
            string Site = $@"SM4 subgroup sites={Sites} states=\d+ lanes=";
            Check(Builtin || (Count(Site + @"\d+ width=32" + End) == 7 &&
                Line(Site + "105 width=32")),
                    "Missing active-lane sites or partial subgroup.");
            var Parts = Regex.Split(Text, Prefix + Submit + 1 + End);
            Check(Parts.Length == 8, "Incomplete subgroup submissions.");
            int I = 0;
            foreach (string Size in new[] { "1,1,1", "32,1,1", "1,32,1",
                "1,1,32",
                "32,4,1", "1,4,32", "3,5,7" })
            {
                Check(Count(@"Compute profile=\w+ verified local=" + Size +
                    " storage=1 (scatter=[01] )?phases=" + (Builtin ? 0 : 1) +
                        End) == 1 &&
                    Regex.IsMatch(Parts[I++], Prefix + Work + "4,2,2 " + Any +
                        Prefix + Readback + Bytes + End),
                            "Missing subgroup grid: " + Size);
            }
        }
    }
}
