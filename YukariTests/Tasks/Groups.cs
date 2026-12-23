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

        private void CheckFence()
        {
            int Values = Name.Contains(".message_passing.") ? 5 : 4;
            CheckBank(1458);
            Check(Line(
                $@"DXBC {Worker} indexable=x\d+ rows=729 components=4") &&
                Line(
                    $"SM4 private values={Values} packedRows=2 scratch=0 lanes=729") &&
                Count("Specialization id=0 bits=27" + End) == 3 &&
                Line("Specialization id=1 bits=8") &&
                Line(
                    @"Compute profile=\w+ verified local=27,27,1 storage=1 (scatter=1 )?phases=1"),
                "Missing fence specialization, bank or lane state.");
            var Native = Points ? DrawGrid("8,8,1", 64, 0, true) :
                "Dispatch groups=8,8,1 first=0 logical=8 plane=0/1 planes=1 stripes=1" + Then + Event;
            string Path = Prefix +
                "Compute output set=0 binding=2 bytes=186624" + Then +
                Work + "8,8,1 passes=1 batch=0" + Then + Native + Then +
                    Readback + 186624 + End;
            var Parts = Regex.Split(Text, Prefix + Submit + 50 + End);
            Check(Parts.Length == 5 && StorageReads == 200 && Calls == 200 &&
                Submitted == 200 && StorageShaders == 1 &&
                Parts.Take(4).All(Part => Regex.Matches(Part,
                    Path).Count == 50),
                "Incomplete fence submissions, completion or flag readback.");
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
