// SPDX-License-Identifier: MIT

using System;
using System.Text.RegularExpressions;
using static Yukari.Tests.Files;

namespace Yukari.Tests
{
    internal sealed partial class Evidence
    {
        private void CheckQueues()
        {
            bool Priority =
                Is(@"^dEQP-VK\.api\.device_init\.create_device_queue_priorities\." +
                "(basic|concurrent_submission)$");
            bool Basic =
                Is(@"^dEQP-VK\.synchronization\.basic\.binary_semaphore\.multi_queue(_typed)?$");
            var Copy = Regex.Match(Name,
                @"^dEQP-VK\.synchronization\.op\.multi_queue\." +
                @"binary_semaphore\.write_(copy_buffer|fill_buffer|update_buffer|" +
                @"ssbo_compute)_read_(copy_buffer|ssbo_compute)\.buffer_(16384|262144)_exclusive$");
            const string Handle = "vkGetDeviceQueue family=0 index=";
            const string Create = "vkCreateDevice queues=2 compute=1 ";
            if (!Priority && !Basic && !Copy.Success)
            {
                if (Name.EndsWith(".create_device_various_queue_counts.basic"))
                {
                    Check(Line("vkCreateDevice queues=1 compute=1 " + Any +
                        Prefix +
                        Handle + "0 valid=1" + End + Any + Prefix + Create +
                            Any + Prefix +
                        Handle + "0 valid=1" + Then + Handle + "1 valid=1"),
                        "Missing queue counts.");
                }
                if (Is(@"\.basic\.binary_semaphore\.one_queue(_typed)?$"))
                {
                    Check(Line("Binary wait=0 signal=1" + Then +
                        "Binary wait=1 signal=0"),
                        "Missing semaphore pair.");
                }
                return;
            }
            Check(Has(Create) && Line(Handle + "0 valid=1") && Line(Handle +
                "1 valid=1") &&
                (!Priority || Line("Queue create index=0 priority=0" + Then +
                    "Queue create index=1 priority=1")),
                        "Missing queues or priorities.");
            if (Priority && Leaf == "basic")
            {
                return;
            }
            var Order = Basic ? new[] { 0, 1, 1, 0 } : new[] { 0, 1 };
            int Fence = Copy.Success ? 0 : 1;
            var Begins = All(@"Queue index=\d+ commands=");
            var Ends = All(@"Queue index=\d+ drained=");
            Check(Begins.Count == Order.Length && Ends.Count == Order.Length,
                "Missing queue submission or drain.");
            if (Priority && Begins[0].Value.Contains("index=1 "))
            {
                Array.Reverse(Order);
            }
            int Compute = 0;
            for (int I = 0; I < Order.Length; ++I)
            {
                int Index = Order[I];
                int Wait = !Priority && I > 0 ? 1 : 0;
                int Signal = Basic || (Copy.Success && I == 0) ? 1 : 0;
                int Start = Begins[I].Index;
                int Stop = Ends[I].Index;
                Check(Stop > Start && (I == 0 || Ends[I - 1].Index < Start),
                    "Overlapping native queue executions.");
                string Part = Text.Substring(Start, Stop - Start);
                var Flags = $"wait={Wait} signal={Signal}" + End;
                var Tail = Prefix +
                    $"Queue index={Index} drained=1 fence={Fence}" + End;
                Check(Regex.IsMatch(Part, Prefix +
                    $"Queue index={Index} commands=1 " + Flags) &&
                    Regex.IsMatch(Text.Substring(Stop), @"\A" + Tail) &&
                    (Priority || Regex.IsMatch(Part, Prefix + "Binary " +
                        Flags)),
                    "Incorrect queue, semaphore or fence order.");
                if (Basic)
                {
                    continue;
                }
                int Bytes = Priority ? 4194304 : Number(Copy, 3);
                string Op = Priority ? "fill_buffer" : Copy.Groups[I + 1].Value;
                string Path;
                if (Op == "ssbo_compute")
                {
                    ++Compute;
                    CheckQueueGrid(Part, Bytes);
                    Path = $"Compute output set=0 binding=1 bytes={Bytes}" +
                        Then +
                        Work + Single + Then + Command +
                            @" groups=1,1,1 [^\r\n]+" +
                        Then + Event + End + Any + Prefix + Readback + Bytes +
                            Then + Submit + 1;
                }
                else
                {
                    string Kind = Op == "copy_buffer" ? "Copy" :
                        Op == "fill_buffer" ? "Fill" : "Update";
                    Path =
                        $"Transfer {Kind} source=0 destination=0 bytes={Bytes}" +
                        End + Any + Prefix + Event;
                    if (Index != 0 || Priority)
                    {
                        Path += Then + Api + " staging readback bytes=" + Bytes;
                    }
                }
                Check(Regex.IsMatch(Part, Prefix + Path + End),
                    "Missing interqueue data path.");
            }
            Check(Compute == StorageReads && Compute == StorageShaders,
                "Incorrect interqueue shader count.");
            CheckCompute = Compute > 0;
        }

        private void CheckQueueGrid(string Part, int Bytes)
        {
            if (!Points)
            {
                Check(Regex.Matches(Part, Prefix + Direct + Then + Event +
                    End).Count == 1,
                    "Missing interqueue dispatch.");
                return;
            }
            var Rows = Regex.Matches(Part, Prefix +
                @"DrawInstanced groups=1,1,1 expected=1 VSInvocations=1 PSInvocations=(\d+) draws=1" +
                Then + Event + Then + Api +
                    @" scatter GSInvocations=1 points=(\d+) skip=(\d+) more=(\d)" + End);
            int Skip = 0;
            foreach (Match Row in Rows)
            {
                int Left = Bytes / 4 - Skip;
                int More = Left > 96 ? 1 : 0;
                int Sent = More != 0 ? 97 : Left;
                Check(Left > 0 && Number(Row, 1) == Pixels * Sent &&
                    Number(Row, 2) == Sent && Number(Row, 3) == Skip &&
                        Number(Row, 4) == More,
                    "Incorrect interqueue continuation.");
                Skip += Sent - More;
            }
            Check(Skip * 4 == Bytes, "Incomplete interqueue scatter.");
        }
    }
}
