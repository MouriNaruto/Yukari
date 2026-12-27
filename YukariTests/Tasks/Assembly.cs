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
        private string AssemblySource =>
            Node.SelectNodes(".//SpirVAssemblySource")
            .Cast<XmlNode>().Single().InnerText;

        // Reconstruct shared words and the original call graph from the QPA,
        // independently of the compiler's chosen representation.
        private void CheckSharedLayout(bool Native)
        {
            var Words = new Dictionary<string, int>();
            var Sizes = new Dictionary<string, int>();
            var Labels = new Dictionary<string, int>();
            var Calls = new Dictionary<string, List<string>>();
            var Sites = new Dictionary<string, int>();
            string Entry = null, Current = null;
            string Source = AssemblySource;
            int Total = 0;
            foreach (string Line in Regex.Split(Source, Next))
            {
                var Point = Regex.Match(Line,
                    @"^OpEntryPoint GLCompute (%\d+) ");
                if (Point.Success)
                {
                    Entry = Point.Groups[1].Value;
                }
                var Value = Regex.Match(Line, @"^(%\d+) = Op(\w+)(?: (.*))?$");
                if (!Value.Success)
                {
                    continue;
                }
                string Id = Value.Groups[1].Value;
                var Args = Value.Groups[3].Value.Split(' ');
                string A = Args[0];
                string B = Args.ElementAtOrDefault(1);
                switch (Value.Groups[2].Value)
                {
                    case "TypeBool":
                    case "TypeInt" when A == "32":
                    case "TypeFloat" when A == "32":
                        Words[Id] = 1;
                        break;
                    case "TypeVector":
                    case "TypeMatrix":
                        Words[Id] = checked(Words[A] * int.Parse(B));
                        break;
                    case "TypeArray":
                        Words[Id] = checked(Words[A] * Sizes[B]);
                        break;
                    case "TypeStruct":
                        Words[Id] = Args.Sum(Arg => Words[Arg]);
                        break;
                    case "Constant" when int.TryParse(B, out int Size):
                        Sizes[Id] = Size;
                        break;
                    case "TypePointer" when A == "Workgroup":
                        Words[Id] = Words[B];
                        break;
                    case "Variable" when B == "Workgroup":
                        Total = checked(Total + Words[A]);
                        break;
                    case "Function":
                        Current = Id;
                        Labels[Id] = 0;
                        Calls[Id] = new List<string>();
                        break;
                    case "Label":
                        ++Labels[Current];
                        break;
                    case "FunctionCall":
                        Calls[Current].Add(B);
                        Sites.TryGetValue(B, out int Count);
                        Sites[B] = Count + 1;
                        break;
                }
            }
            var Queue = new Queue<string>();
            Queue.Enqueue(Entry);
            int Expanded = 0, Blocks = 0;
            bool Isolated = false;
            while (Queue.Count > 0)
            {
                string Id = Queue.Dequeue();
                Check(Labels[Id] > 0 && Expanded <= 4096, "Bad call graph.");
                foreach (string Target in Calls[Id])
                {
                    ++Expanded;
                    Queue.Enqueue(Target);
                    if (Labels[Target] > 1)
                    {
                        Blocks += Labels[Target];
                        Isolated |= Sites[Target] > 1;
                    }
                }
            }
            Check(Expanded > 0 && Total > 0 && Total <= 4096 &&
                Regex.Matches(Source,
                    "(?m)^Op(Control|Memory)Barrier ").Count == 2 &&
                Regex.IsMatch(Source, @"OpControlBarrier .*\nOpMemoryBarrier "),
                "Missing shared objects, calls or barriers.");
            string Plan = Isolated ? $"isolated helpers={Calls.Count - 1}" :
                $"calls expanded={Expanded} aliased=0";
            Check(Node["Result"].InnerText == "Counter value OK" &&
                Line("SM4 " + Plan) &&
                (Isolated || Blocks == 0 ||
                    Line(
                        $@"SM4 helper blocks={Blocks} split=[1-9]\d* precise=0")),
                "Missing helper graph or shared counter.");
            if (Native)
            {
                var Shared = All(@"DXBC cs_5_0 shared=g\d+ bytes=(\d+)" + End);
                int Bytes = Shared.Cast<Match>().Sum(Item => Number(Item, 1));
                // The native singleton bank performs one interlocked read
                // per scalar. Neither constant forwarding nor an unused TGSM
                // declaration proves the original layout was exercised.
                var Code = All("DXBC cs_5_0 threads=1,1,1 uavMask=1 " +
                    @"barriers=([1-9]\d*) interlocked=([1-9]\d*)" + End);
                Check(Shared.Count == 1 && Bytes == Total * 4 &&
                    Line($"SM5 shared word layout bytes={Bytes}") &&
                    Code.Count == 1 && Number(Code[0], 2) >= Total &&
                    this.Calls == 1 && StorageReads == 1 && Submitted == 1 &&
                    Line("Compute UAV u0 set=0 binding=0 bytes=4" + Then +
                        "Compute output set=0 binding=0 bytes=4" + Then +
                        Work + Single + Then + "D3D11 native UAVs=1" + Then +
                        Direct + Then + Event + Then + Readback + 4 + Then +
                        Submit + 1),
                    "Missing native shared layout or counter.");
                return;
            }
            Check(Line(
                $"SM4 shared allocation bytes={Total * 4} capacity=32768" +
                Then +
                    $"SM4 shared registers=1024 words={Total} base={4096 - Total}") &&
                Line($"DXBC {Worker} words=t0") &&
                    Line("Compute output set=0 binding=0 bytes=4"),
                "Missing shared layout or counter binding.");
            SingleGrid(1, 1, 1, 4, 1, 128);
        }

        private void CheckPrecision()
        {
            string Code = AssemblySource;
            int Remaining = Number(Node.SelectNodes("Text").Cast<XmlNode>()
                .Select(Item => Regex.Match(Item.InnerText,
                    @"^All ([1-9]\d*) inputs passed\.$"))
                .Single(Item => Item.Success), 1);
            int Width = Leaf.StartsWith("vec") ? int.Parse(Leaf.Substring(3)) :
                1;
            int Words = Name.Contains(".dot.") ? 1 : Width;
            int Arity = Name.Contains(".fma.") ? 3 : Is(@"\.(div|dot)\.") ? 2 :
                1;
            int Input = 4 * Arity * (Width == 3 ? 4 : Width);
            int Stride = Words == 3 ? 16 : Words * 4;
            string Id(string Pattern) => Regex.Match(Code,
                "(?m)^" + Pattern + End).Groups[1].Value;
            for (int Binding = 0; Binding < 2; ++Binding)
            {
                var Buffer = Id(@"OpDecorate (%\d+) Binding " + Binding);
                var Type = Id(Buffer + @" = OpVariable (%\d+) Uniform");
                var Block = Id(Type + @" = OpTypePointer Uniform (%\d+)");
                var Array = Id(Block + @" = OpTypeStruct (%\d+)");
                int Step = Binding == 0 ? Input : Stride;
                Check(Array.Length > 0 && Regex.IsMatch(Code,
                    $"(?m)^OpDecorate {Array} ArrayStride {Step}" + End) &&
                    Regex.IsMatch(Code,
                        $"(?m)^{Array} = OpTypeRuntimeArray ") &&
                    Regex.IsMatch(Code,
                        @"(?m)^OpExecutionMode %\d+ LocalSize 1 1 1" + End),
                    "Incorrect precision stride or local size.");
            }
            // The CTS shader executor batches by maxComputeWorkGroupSize[0].
            int Capacity = Model == "5_0" ? 1024 : 768;
            int Total = (Remaining + Capacity - 1) / Capacity;
            var Outputs = All("Compute output set=");
            string Stage = Words > 1 ? Worker : Profile;
            Check(Outputs.Count == Total && StorageShaders == 1 &&
                StorageReads == Total && Calls == Total &&
                Line(
                    $"DXBC {Stage} grid=b0 bytes={(Points ? 512 : 464)} writable=444 used=1") &&
                Count("Compute inputs=1 push=0 aliases=0 lanes=1 ") == Total &&
                (!Name.Contains(".tanh.") ||
                    Line("SM4 bounded tanh components=" + Words)) &&
                Line($"DXBC {Stage} words=t0"),
                    "Incomplete precision dispatches.");
            foreach (Match Output in Outputs)
            {
                int Rows = Math.Min(Capacity, Remaining);
                Remaining -= Rows;
                int Bytes = Rows * Stride;
                string Grid = Rows + ",1,1";
                string Native = Points ? DrawGrid(Grid, Rows, Words * Rows,
                    Words > 1) :
                    $"Dispatch groups={Grid} first=0 logical={Rows} plane=0/1 planes=1 stripes=1" +
                    Then + Event;
                string Path = @"\G" + Prefix +
                    "Compute output set=0 binding=1 bytes=" + Bytes +
                    Then + Work + Grid + " passes=1 batch=0" + Then + Native +
                    Then + Readback + Bytes + Then + Submit + 1 + End;
                Check(new Regex(Path).IsMatch(Text, Output.Index),
                    "Missing precision batch or output.");
            }
            CheckCompute = true;
        }

        private void CheckReplay()
        {
            if (Name == "dEQP-VK.spirv_assembly.instruction.compute." +
                "spirv_ids_abuse.lots_ids")
            {
                // One invocation iterates over all sixteen words. Check the
                // actual buffers and comparison, not an optimization trace.
                string[] Buffers =
                {
                    "Storage input binding=0 offset=0 whole=1 bytes=64",
                    "Storage input binding=1 offset=0 whole=1 bytes=64",
                    "Compute output set=0 binding=2 bytes=64"
                };
                string Result = Node["Result"].InnerText;
                Check(Result == "Output match with expected" &&
                    Sequence("Storage input binding=|Compute output ", Buffers),
                    "Missing integer chain inputs, output or comparison.");
                CheckCompute = true;
                Submitted = Count(Work);
                SingleGrid(1, 1, 16, 64);
                return;
            }
            var Module = Regex.Match(Name,
                @"^dEQP-VK\.spirv_assembly\.instruction\.(compute|graphics)\." +
                @"(?:spirv_version\.1_(\d)_(?:compute|vertex|fragment)|" +
                @"opmoduleprocessed\.(?:all|opmoduleprocessed_" +
                "(?:vert|frag)))$");
            if (Module.Success)
            {
                bool Compute = Module.Groups[1].Value == "compute";
                bool Processed = !Module.Groups[2].Success;
                int Minor = Processed ? 3 : Number(Module, 2);
                int Expected = Compute ? 1 : 2;
                const string Header = "SPIR-V module version=";
                string Version = $@"0x00010{Minor}00 bytes=[1-9]\d*";
                Check(Count(Header) == Expected &&
                    Count(Header + Version + End) == Expected,
                    "Missing requested SPIR-V module version.");
                if (Compute)
                {
                    int Width = Processed ? 10 : 100;
                    Check(Line("Compute output set=0 binding=1 bytes=" +
                        Width * 4), "Missing SPIR-V output buffer.");
                    CheckCompute = true;
                    Submitted = Count(Work);
                    SingleGrid(Width, 1, Width, Width * 4, DirectVertex: true);
                }
                else
                {
                    string Later = End + Any + Prefix;
                    Check(VertexShaders > 0 && PixelShaders > 0 &&
                        Draws == 1 && ImageReads == 1 &&
                        Line(Api + " draw vertices=12 " + Normal + Later +
                            Event + Later + Api + " image read format=37 " +
                            "width=256 height=256 pitch=1024"),
                        "Missing SPIR-V graphics execution or readback.");
                }
                return;
            }
            if (Is(@"^dEQP-VK\.glsl\.builtin\.precision\.(div|dot|exp2?|fma|" +
                @"inversesqrt|log2?|sqrt|tanh)\.highp\.(scalar|vec[234])$"))
            {
                CheckPrecision();
                return;
            }
            var Vector = Regex.Match(Name,
                @"^dEQP-VK\.glsl\.indexing\.vector_subscript\." +
                "vec([234])_dynamic(_loop)?_subscript_write_dynamic(_loop)?_" +
                "subscript_read_(fragment|vertex)$");
            if (Vector.Success)
            {
                int Writes = Vector.Groups[2].Success ? 1 : Number(Vector, 1);
                int Reads = Vector.Groups[3].Success ? 1 : Number(Vector, 1);
                string Stage = Vector.Groups[4].Value == "vertex" ? "vs" : "ps";
                int Vertices = Stage == "vs" ? 48600 : 96;
                string Later = End + Any + Prefix;
                Check(Draws == 1 && ImageReads == 1 &&
                    Line($"SM4 local vector reads={Reads} writes={Writes}" +
                        Later +
                        $@"Graphics profile={Stage}_{Model} verified bindings=[1-9]\d*" +
                        Later +
                            $"{Api} draw vertices={Vertices} instances=1 depth=0 " +
                        "indexed=1 discard=0" + Later + Event + Later +
                        Api +
                            @" image read format=37 width=128 height=128 pitch=\d+"),
                    "Missing vector component execution or image readback.");
            }
            else if (Is(@"^dEQP-VK\.spirv_assembly\.instruction\.compute\." +
                @"(opphi\.(block|induction|nested|swap|wide|vartype_(array|float|" +
                @"int|mat4|struct|vec3))|opspecconstantop\.(iequal|inotequal|" +
                "i(add|sub|mul)|u(greater|less)than(equal)?|" +
                "logical(and|or|equal|not|notequal)|select))$"))
            {
                Check((!Name.Contains(".opspecconstantop.") ||
                    Line(@"Specialization id=0 bits=\d+" + Then +
                        @"Specialization id=1 bits=\d+")) &&
                    Line("Compute output set=0 binding=1 bytes=400"),
                    "Missing specialization or result binding.");
                CheckCompute = true;
                Submitted = Count(Work);
                SingleGrid(100, 1, 100, 400, DirectVertex: true);
            }
            else
            {
                CheckQueues();
            }
        }
    }
}
