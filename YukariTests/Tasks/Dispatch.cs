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
        private const string Any = @"[\s\S]*?";
        private const string Work = "Compute work groups=";
        private const string Submit = "Compute submit complete dispatches=";
        private const string Single = "1,1,1 passes=1 batch=0";
        private const string Direct =
            "Dispatch groups=1,1,1 first=0 logical=1 " +
            "plane=0/1 planes=1 stripes=1";
        private int Batches;
        private int Submitted;
        private int Calls => Dispatches + VertexDispatches;
        private int Pixels => Test.Backend == "warp" ? 4 : 1;
        private string Then => Next + Prefix;

        private void CheckIndirect()
        {
            int Size = 0;
            var Commands = new List<string>();
            foreach (string Value in Messages)
            {
                var Length = Regex.Match(Value,
                    @"^GL_DISPATCH_INDIRECT_BUFFER size = (\d+)$");
                if (Length.Success)
                {
                    Size = Number(Length, 1);
                }
                var Item = Regex.Match(Value, @"^(\d+): offset = (\d+), " +
                    @"numWorkGroups = \((\d+), (\d+), (\d+)\)$");
                if (!Item.Success)
                {
                    continue;
                }
                int Offset = Number(Item, 2);
                Check(Number(Item, 1) == Commands.Count && Offset % 4 == 0 &&
                    Offset <= Size - 12, "Invalid indirect parameters in QPA.");
                Commands.Add(Offset + " groups=" + Vector(Item, 3));
            }
            bool Generated = Name.Contains(".gen_in_compute.");
            var Parts = Regex.Split(Text, Prefix + "Dispatch indirect offset=");
            string Empty = Leaf switch
            {
                "empty_command" => "0,0,0",
                "empty_command_x" => "0,1,1",
                "empty_command_y" => "1,0,1",
                "empty_command_z" => "1,1,0",
                _ => null
            };
            int Total = (Generated ? 1 : 0) + (Empty == null ? Commands.Count :
                0);
            string Execute = Command + " groups=" + (Model == "5_0" ? "" :
                "1,1,1 ");
            Check(Commands.Count != 0 && Parts.Length == Commands.Count + 1 &&
                StorageShaders == (Generated ? 2 : 1) &&
                    Shaders == StorageShaders &&
                StorageReads == Total && Calls == Total &&
                    Completions == Total &&
                Count(Work) == Total && Count(Execute) == Total &&
                (Empty == null || (Commands.Count == 1 &&
                    Commands[0] == "0 groups=" + Empty)),
                "Indirect command, execution or completion count mismatch.");
            string Done = Any + Prefix + Event + Any + Prefix + Readback;
            if (Generated)
            {
                Check(Regex.IsMatch(Parts[0], Prefix + Work + Single + End +
                    Any +
                    Prefix + Command + " groups=1,1,1 " + Done + Size + End) &&
                    (!Points || Regex.IsMatch(Parts[0], Prefix +
                        "SM4 geometry stream parameter ")),
                    "Missing GPU generation before indirect command.");
            }
            else
            {
                Check(!Regex.IsMatch(Parts[0], Prefix + "(" + Work + "|" +
                    Readback + ")"),
                    "Unexpected work before uploaded indirect command.");
            }
            for (int I = 0; I < Commands.Count; ++I)
            {
                string Expected = Commands[I];
                string Part = Parts[I + 1];
                Check(Regex.IsMatch(Part, "^" + Regex.Escape(Expected) + Next),
                    "Indirect parameter read differs from QPA.");
                string Groups = Expected.Substring(Expected.IndexOf('=') + 1);
                string Batch = Model == "5_0" ? "0" : @"[1-9]\d*";
                string Grid = Model == "5_0" ? Groups + " " : "";
                Check(Empty != null || (!Regex.IsMatch(Groups, "(^|,)0(,|$)") &&
                    Regex.IsMatch(Part, Prefix + Work + Groups +
                        " passes=1 batch=" +
                        Batch + End) && Regex.IsMatch(Part, Prefix + Execute +
                            Grid +
                            Done + "16" + End)), "Missing indirect execution.");
            }
            EmptyIndirect = Total == 0;
            Check(!EmptyIndirect || !Has("(Ordered batch |Compute submit |" +
                "Compute output |DrawInstanced |Dispatch groups=)"),
                "Unexpected execution for empty indirect grid.");
        }

        private static string Vector(Match Item, int Index = 1) =>
            Item.Groups[Index].Value + "," + Item.Groups[Index + 1].Value +
                "," +
            Item.Groups[Index + 2].Value;

        private void CheckBatches()
        {
            var Works = All(Work + @"([1-9]\d*),([1-9]\d*),([1-9]\d*) " +
                @"passes=([1-9]\d*) batch=(\d+)" + End);
            var Groups = All(@"Ordered batch origin=(\d+),(\d+),(\d+) " +
                @"groups=([1-9]\d*)" + End);
            var Submits = All(Submit + @"([1-9]\d*)" + End);
            Submitted = Submits.Cast<Match>().Sum(Item => Number(Item, 1));
            Check(Submitted > 0 && Works.Count == Submitted &&
                Submits[Submits.Count - 1].Index > Works[Submitted - 1].Index,
                "Missing compute work or submission.");
            var Declared = All(@"SM4 ordered [^\r\n]* batch=(\d+)" + End)
                .Cast<Match>().Select(Item => Number(Item, 1)).ToArray();
            long Reads = 0;
            foreach (Match Item in Works)
            {
                long X = Number(Item, 1);
                long Y = Number(Item, 2);
                long Total = checked(X * Y * Number(Item, 3));
                int Passes = Number(Item, 4);
                int Capacity = Number(Item, 5);
                Check(Passes == 1 || Line("Compute storage passes=" + Passes),
                    "Missing output replay.");
                if (Capacity == 0)
                {
                    Reads += Passes;
                    continue;
                }
                Check(Declared.Contains(Capacity),
                    "Undeclared ordered batch size.");
                for (long First = 0; First < Total; First += Capacity)
                {
                    Check(Batches < Groups.Count, "Missing ordered batch.");
                    var Batch = Groups[Batches++];
                    long A = Number(Batch, 1), B = Number(Batch, 2), C =
                        Number(Batch, 3);
                    Check(Batch.Index > Item.Index && A < X && B < Y &&
                        A + X * (B + Y * C) == First &&
                        Number(Batch, 4) == Math.Min(Total - First, Capacity),
                        "Incorrect ordered batch origin or coverage.");
                    Reads += Passes;
                }
            }
            Check(Batches == Groups.Count && StorageReads == Reads,
                "Incorrect batch or storage readback count.");
        }

        private void CheckDynamic()
        {
            const string Offset = "Dynamic offset ";
            var Offsets = All(Offset +
                @"set=\d+ binding=\d+ element=\d+ bytes=\d+" + End);
            if (Name.EndsWith(".basic.unbound_dynamic_buffer_descriptor_set"))
            {
                Check(Offsets.Count == 2 && new[] { 0, 1 }.All(I =>
                    Offsets[I].Value.TrimEnd().EndsWith(
                        $"set={I * 2} binding=0 element=0 bytes=0")),
                    "Unexpected offsets across an unbound set.");
                return;
            }
            bool Compute = Name.Contains(".compute.");
            var Sets = new List<int> { 0 };
            if (Name.Contains(".multiple_descriptor_sets."))
            {
                Sets.Add(1);
            }
            if (Name.Contains(".multiple_discontiguous_descriptor_sets."))
            {
                Sets.Add(2);
            }
            bool Array = Name.Contains(".descriptor_array.");
            int I = 0;
            foreach (int Set in Sets)
            {
                int First = Compute && Set == 0 ? 1 : 0;
                var Bindings = new List<int> { First };
                if (Array)
                {
                    Bindings.Add(First);
                }
                if (Name.Contains(".multiple_arbitrary_descriptors."))
                {
                    Bindings = new List<int> { 32766, 65534 };
                }
                if (Name.Contains(".multiple_contiguous_descriptors."))
                {
                    Bindings.Add(First + 1);
                }
                if (Name.Contains(".multiple_discontiguous_descriptors."))
                {
                    Bindings.Add(First + 2);
                }
                for (int N = 0; N < Bindings.Count; ++N, ++I)
                {
                    int Element = Array ? N : 0;
                    // Graphics restarts the offset sequence for each set;
                    // compute alternates across the complete buffer list.
                    int Bytes = 512 + 256 * (Compute ? I % 2 : N);
                    Check(I < Offsets.Count &&
                        Offsets[I].Value.TrimEnd().EndsWith(
                        $"set={Set} binding={Bindings[N]} element={Element} bytes={Bytes}"),
                        "Unexpected dynamic offset order, element or bytes.");
                }
            }
            Check(Offsets.Count == I && (!Array ||
                Line("SM4 descriptor array elements=" + I)) &&
                (Compute ? !Name.Contains(".uniform_buffer_dynamic.compute.") ||
                    Has("Compute uniform slot=") : Draws > 0 &&
                        ImageReads > 0 && Uniforms > 0),
                "Missing descriptor array or dynamic binding evidence.");
        }

        private void CheckOverwrite()
        {
            string Image = "format=41 width=2 height=2 pitch=8" + End;
            Check(StorageShaders == 1 && StorageReads == 4 && Calls == 4 &&
                Line("SM4 packed push member=3 words=4") && Line(Submit + 4) &&
                Has(Api + " image read " + Image),
                    "Missing packed push or final image.");
            foreach (var Pattern in new[] { Work + Single + Then + Command +
                @" groups=1,1,1 [^\r\n]+" + Then + Event + End,
                "Compute integer image extent=2,2 bytes=16 slot=1" + End,
                @"Compute inputs=\d+ push=1 aliases=0 lanes=1 ", Readback + 16 +
                    End,
                Api + " image upload " + Image })
            {
                Check(Count(Pattern) == 4,
                    "Incomplete push overwrite or publication.");
            }
        }
    }
}
