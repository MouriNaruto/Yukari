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
        private void CheckArrayLength()
        {
            bool Offset = !Leaf.Contains("_no_offset_");
            bool Whole = Leaf.EndsWith("_whole_size");
            int Size = Offset ? 512 : 256;
            int Start = Offset ? 4 : 0;
            int Bytes = Whole ? Size - Start : Offset ? 32 : 256;
            ulong Length = Whole ? ulong.MaxValue : (ulong)Bytes;
            int Words = Bytes / 4;
            Check(Node["Result"].InnerText == "Got expected array size" &&
                Messages.Contains($"Buffer size {Size} offset {Start} " +
                    $"length {Length} element size 4 expected array size: " +
                    $"{Words} actual array size: {Words}") &&
                // The default CTS device disables robust buffer access.
                Line("Device robustBufferAccess=0" + End + Any + Prefix +
                    $"Storage input binding=0 offset={Start} " +
                    $"whole={(Whole ? 1 : 0)} bytes={Bytes}" + Then +
                    "Compute inputs=1 push=0 aliases=0 lanes=1 scatter=0" +
                    Then + "Compute output set=0 binding=1 bytes=8" + Then +
                    Work + Single), "Wrong descriptor range or array length.");
            SingleGrid(1, 1, 1, 8, DirectVertex: true);
        }

        private void CheckStorageAtomic(bool Native)
        {
            string Operation = Leaf switch
            {
                "iadd" => "IAdd",
                "isub" => "ISub",
                "iinc" => "IIncrement",
                "idec" => "IDecrement",
                "store" => "Store",
                "load" => "Load",
                "compex" => "CompareExchange",
                _ => throw new InvalidOperationException("Unknown atomic.")
            };
            string Source = AssemblySource;
            const string Extension = "SPV_KHR_storage_buffer_storage_class";
            Check(Node["Result"].InnerText == "Output match with expected" &&
                Source.Contains($"OpExtension \"{Extension}\"") &&
                Regex.IsMatch(Source, @"(?m)^(%\w+) += OpTypeInt 32 1\r?$" +
                    @"[\s\S]*?OpTypeRuntimeArray \1\b") &&
                Regex.Matches(Source, @"OpVariable %\w+ StorageBuffer\b")
                    .Count == 2 &&
                Regex.Matches(Source, @"\bOpAtomic\w+").Cast<Match>()
                    .Select(Item => Item.Value).SequenceEqual(
                        new[] { "OpAtomic" + Operation }),
                "Wrong StorageBuffer assembly or output comparison.");

            const int Groups = 65535;
            const int ArrayBytes = Groups * 4;
            bool Scalar = Leaf.StartsWith("i");
            bool Load = Leaf == "load";
            int Bytes = Scalar ? 4 : ArrayBytes;
            int Batch = Native ? 0 : Leaf == "compex" ? 64 : 128;
            string Grid = $"{Groups},1,1";
            int Binding = Native && Load &&
                Has("Compute UAV u0 set=0 binding=0 ") ? 0 : 1;
            // queuePass binds the input with VK_WHOLE_SIZE. Only the output
            // descriptor specifies an explicit byte count.
            bool Reads = Leaf != "iinc" && Leaf != "idec" && !(Native && Load);
            Check(Submitted == 1 && Native == (Model == "5_0") &&
                Line($"Compute output set=0 binding={Binding} bytes={Bytes}" +
                    Then + Work + Grid + " passes=1 batch=" + Batch) &&
                (!Reads || Line("Storage input binding=0 offset=0 whole=1 " +
                    "bytes=" + ArrayBytes)),
                "Wrong atomic inputs, output or grid.");
            if (Native)
            {
                // CheckAtomicOutputs already verifies both UAVs for a load.
                Check(Load || (Calls == 1 &&
                    Line("Compute UAV u0 set=0 binding=1 bytes=" + Bytes) &&
                    Line(Work + Grid + " passes=1 batch=0" + Then +
                        "D3D11 native UAVs=1" + Then +
                        $"Dispatch groups={Grid} first=0 logical={Groups} " +
                        "plane=0/1 planes=1 stripes=1" + Then + Event + Then +
                        Readback + Bytes + Then + Submit + 1)),
                    "Incomplete native atomic execution.");
                return;
            }

            IEnumerable<string> Execution()
            {
                yield return Work + Grid + " passes=1 batch=" + Batch;
                for (int First = 0; First < Groups; First += Batch)
                {
                    int Count = Math.Min(Batch, Groups - First);
                    yield return $"Ordered batch origin={First},0,0 " +
                        $"groups={Count}";
                    if (Points)
                    {
                        // Repeated writes to one address publish one word.
                        // A full stream emits a continuation marker as well.
                        int Words = Scalar ? 1 : Count;
                        for (int Skip = 0; Skip < Words; Skip += 96)
                        {
                            int Left = Words - Skip;
                            int Emitted = Math.Min(Left, 97);
                            yield return "DrawInstanced groups=1,1,1 " +
                                "expected=1 VSInvocations=1 PSInvocations=" +
                                Pixels * Emitted + " draws=1";
                            yield return Event;
                            yield return Api + " scatter GSInvocations=1 " +
                                $"points={Emitted} skip={Skip} " +
                                $"more={(Left > 96 ? 1 : 0)}";
                        }
                    }
                    else
                    {
                        yield return Direct;
                        yield return Event;
                    }
                    yield return Readback + Bytes;
                }
                yield return Submit + 1;
            }
            Check(Line($"Compute profile={Profile} verified local=1,1,1 " +
                "storage=1" + (Points ? " scatter=1" : "") + " phases=1") &&
                Sequence(Work + "|Ordered batch |" + Command + " groups=|" +
                    Event + "|" + Api + " scatter |" + Readback + "|" + Submit,
                    Execution()), "Incorrect atomic batch execution.");
        }
    }
}
