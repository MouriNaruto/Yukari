// SPDX-License-Identifier: MIT

using System.Collections.Generic;
using System.Linq;
using System.Text.RegularExpressions;
using static Yukari.Tests.Files;

namespace Yukari.Tests
{
    internal sealed partial class Evidence
    {
        private void CheckTimeline()
        {
            const string Queue = "Timeline queue=0 ";
            const string Fence = "Timeline fence queue=0";
            var Steps = new List<string> { "Timeline initial=0" };
            string Result = Node["Result"].InnerText;
            string Expected = "Pass";
            switch (Leaf)
            {
                case "ignore_timeline_semaphore_info":
                    // The two one-element value arrays do not describe any
                    // timeline operations. Both sets of 64 handles are binary.
                    CheckCompute = true;
                    CheckBatches();
                    SingleGrid(1, 1, 1, 4, DirectVertex: true);
                    var Binary = Enumerable.Repeat("Binary typed", 128).Concat(
                        new[]
                        {
                            "Binary wait=0 signal=64",
                            "Compute inputs=0 push=1 aliases=0 " +
                                "lanes=1 scatter=0",
                            "Compute output set=0 binding=0 bytes=4",
                            Work + Single,
                            Submit + 1,
                            "Binary wait=64 signal=64",
                            "Binary wait=64 signal=0"
                        });
                    Check(Result == "Pass" && (!Points || PixelShaders > 0) &&
                        Sequence("Timeline (?!difference=)|Binary |" +
                            "Compute inputs=|Compute output |" + Work + "|" +
                            Submit, Binary),
                        "Missing binary semaphore handoff or push result.");
                    return;
                case "chain":
                    Expected = "Basic semaphore chain test passed";
                    // Each wait uses the preceding zero-based loop index.
                    // Only the last wait catches up with the signal value.
                    for (int I = 0; I < 32768; ++I)
                    {
                        if (I > 0)
                        {
                            Steps.Add(Queue + $"wait={I - 1} commands=0");
                        }
                        Steps.Add(Queue + $"signal={I + 1} commands=0");
                    }
                    Steps.Add(Queue + "wait=32768 commands=0");
                    Steps.Add(Fence);
                    break;
                case "one_queue":
                    Expected = "Basic semaphore tests with one queue passed";
                    Steps.Add(Queue + "signal=1 commands=1");
                    Steps.Add(Queue + "wait=1 commands=1");
                    Steps.Add(Fence);
                    break;
                case "multi_queue":
                    Expected = "Basic semaphore tests with multi queue passed";
                    CheckTimelineQueues(Steps);
                    break;
                case "two_threads":
                    // An observation may be logged before its signal. Check
                    // both streams in order and the value seen by each wait.
                    for (int I = 1; I <= 2; ++I)
                    {
                        Steps.Add($"Timeline target={I} observed={I}");
                        Steps.Add("Timeline host ready=1 count=1 any=1 " +
                            "timeout=50000000");
                    }
                    var Signals = new[] { "Timeline host signal=1",
                        "Timeline host signal=2" };
                    Check(Result == Expected &&
                        Sequence("Timeline host signal=", Signals) &&
                        Sequence("Timeline (?!difference=|host signal=)|" +
                            "Binary |Queue index=", Steps),
                        "Missing host timeline handoff.");
                    return;
                case "host_wait_before_signal":
                    Expected = "Wait success";
                    CheckDeferredTimeline(Steps);
                    break;
                case "initial_value":
                    Expected = "Initial value correct";
                    string Initial = Find(@"Timeline initial=([1-9]\d*)" + End)
                        .Groups[1].Value;
                    Check(ulong.TryParse(Initial, out ulong Value) &&
                        Value < ulong.MaxValue &&
                        Line("Timeline difference=" + ulong.MaxValue),
                        "Missing nonzero initial value or timeline limits.");
                    Steps.Add("Timeline initial=" + Initial);
                    Steps.Add("Timeline target=0 observed=0");
                    Steps.Add("Timeline host ready=1 count=1 any=0 timeout=0");
                    Steps.Add(Queue + "wait=0 commands=0");
                    Steps.Add("Timeline counter=0");
                    Steps.Add($"Timeline target={Initial} observed={Initial}");
                    Steps.Add("Timeline host ready=1 count=1 any=0 timeout=0");
                    Steps.Add("Timeline counter=" + Initial);
                    break;
                case "max_difference_value":
                    // The concurrent monotonicity checker can read the
                    // counter between any two operations.
                    Steps.Add("Timeline host signal=1");
                    for (int I = 0; I < 20; ++I)
                    {
                        ulong Signal = I < 10 ? (ulong)I + 2 :
                            ulong.MaxValue - (ulong)(19 - I);
                        Steps.Add(Queue + $"signal={Signal} commands=0");
                    }
                    Check(Result == "Value monotonically increasing" &&
                        Line("Timeline difference=" + ulong.MaxValue) &&
                        Line("Timeline counter=" + ulong.MaxValue) &&
                        Sequence("Timeline (?!difference=|counter=)|" +
                            "Binary |Queue index=", Steps),
                        "Missing full range timeline signals or counter.");
                    return;
                default:
                    if (Starts("synchronization.timeline_semaphore.wait."))
                    {
                        Expected = CheckTimelineSet(Steps);
                        break;
                    }
                    Check(Is(@"\.wait_for_(any|all)_(current|lesser)_value$"),
                        "Unexpected timeline operation.");
                    int Any = Leaf.Contains("_any_") ? 1 : 0;
                    int Current = Leaf.Contains("_lesser_") ? 4 : 1;
                    Steps.Add("Timeline host signal=" + Current);
                    Steps.Add("Timeline target=1 observed=" + Current);
                    Steps.Add($"Timeline host ready=1 count=1 any={Any} " +
                        "timeout=0");
                    break;
            }
            const string Operations = "Timeline (?!difference=)|Binary |" +
                "Queue index=";
            Check(Result == Expected && Sequence(Operations, Steps),
                "Incorrect timeline semaphore execution or result.");
        }

        private void CheckSemaphoreQueues()
        {
            Check(Has("vkCreateDevice queues=2 compute=1 ") &&
                Line("vkGetDeviceQueue family=0 index=0 valid=1") &&
                Line("vkGetDeviceQueue family=0 index=1 valid=1"),
                "Missing semaphore queues.");
        }

        private void CheckSemaphoreDraws()
        {
            CheckSemaphoreQueues();
            bool Timeline = Leaf == "timeline_semaphores";
            var Steps = new List<string>();
            Steps.Add(Timeline ? "Timeline initial=0" : "Binary typed");
            for (int Pass = 0; Pass < 2; ++Pass)
            {
                Steps.Add("Render pass version=1 subpasses=1 views=0x0");
                Steps.Add($"Graphics profile=ps_{Model} verified bindings=0");
                Steps.Add($"Graphics profile=vs_{Model} verified bindings=0");
                Steps.Add("Attachment first use index=0 format=37 samples=1 " +
                    "layout=2 load=1 store=0 stencil=2,1");
            }
            for (int Index = 0; Index < 2; ++Index)
            {
                if (Timeline && Index == 1)
                {
                    Steps.Add("Timeline queue=1 wait=1 commands=1");
                }
                string Flags = $"wait={Index} signal={1 - Index}";
                Steps.Add($"Queue index={Index} commands=1 " + Flags);
                Steps.Add("Clear format=37 mip=0 slice=4294967295 " +
                    "aspect=1 rect=0,0,256x256 draw=0");
                Steps.Add(Api + " draw vertices=3 " + Normal);
                Steps.Add(Event);
                Steps.Add(Api + " image read format=37 width=256 " +
                    "height=256 pitch=1024");
                Steps.Add(Event);
                Steps.Add("Image to buffer format=37 aspect=1 mip=0 " +
                    "size=256x256 pitch=1024");
                if (Timeline)
                {
                    if (Index == 0)
                    {
                        Steps.Add("Timeline queue=0 signal=1 commands=1");
                    }
                    Steps.Add($"Timeline fence queue={Index}");
                }
                else
                {
                    Steps.Add("Binary " + Flags);
                }
                Steps.Add($"Queue index={Index} drained=1 fence=1");
            }
            // The original case logs both images but compares neither.
            var Images = Node.SelectNodes("Image[@Name='result' and " +
                "@Width='256' and @Height='256' and @Format='RGBA8888']");
            Check(Node["Result"].InnerText ==
                "synchronization-semaphores passed" && Images.Count == 2 &&
                !string.IsNullOrWhiteSpace(Images[0].InnerText) &&
                !string.IsNullOrWhiteSpace(Images[1].InnerText) &&
                Images[0].InnerText != Images[1].InnerText &&
                Sequence("Timeline (?!difference=)|Binary |Queue index=|" +
                    "Render pass |Graphics profile=|Attachment first use |" +
                    "Clear format=|Image to buffer |" + Event + "|" + Api +
                    " (draw |image read )", Steps),
                "Missing two-queue semaphore draw or readback.");
        }

        private void CheckTimelineQueues(List<string> Steps)
        {
            CheckSemaphoreQueues();
            int Signal = 0;
            foreach (int Index in new[] { 0, 1, 1, 0 })
            {
                int Wait = Signal % 2;
                string Queue = $"Timeline queue={Index} ";
                if (Wait != 0)
                {
                    Steps.Add(Queue + $"wait={Signal} commands=1");
                }
                Steps.Add($"Queue index={Index} commands=1 wait={Wait} " +
                    "signal=1");
                ++Signal;
                Steps.Add(Queue + $"signal={Signal} commands=1");
                Steps.Add($"Timeline fence queue={Index}");
                Steps.Add($"Queue index={Index} drained=1 fence=1");
            }
        }

        private void CheckDeferredTimeline(List<string> Steps)
        {
            var Values = All(@"Timeline (host|queue=0) signal=(\d+)")
                .Cast<Match>().Select(Item => Number(Item, 2)).ToArray();
            var Timeout = Find(@"Timeline target=(\d+) observed=0" + End);
            Check(Values.Length == 13 && Values[0] >= 2 &&
                Values[0] <= 10001 && Timeout.Success &&
                Values.Contains(Number(Timeout, 1)),
                "Missing pre-signal timeline timeout.");
            for (int I = 1; I < Values.Length; ++I)
            {
                int Delta = Values[I] - Values[I - 1];
                Check(Delta >= 1 && Delta <= 10000,
                    "Invalid timeline increment.");
                Steps.Add("Timeline blocked queue=0 wait=" + Values[0]);
            }
            Steps.Add($"Timeline target={Number(Timeout, 1)} observed=0");
            Steps.Add("Timeline host ready=0 count=1 any=0 timeout=0");
            Steps.Add("Timeline host signal=" + Values[0]);
            for (int I = 1; I < Values.Length; ++I)
            {
                Steps.Add($"Timeline queue=0 wait={Values[I - 1]} commands=0");
                Steps.Add($"Timeline queue=0 signal={Values[I]} commands=0");
            }
            Steps.Add($"Timeline target={Values[12]} observed={Values[12]}");
            Steps.Add("Timeline host ready=1 count=1 any=0 timeout=" +
                ulong.MaxValue);
        }

        private string CheckTimelineSet(List<string> Steps)
        {
            bool Device = Leaf.EndsWith("_from_device");
            bool Poll = Leaf.StartsWith("poll_");
            bool One = Leaf.StartsWith("one_");
            int Signals = One ? 1 : 100;
            string Source = Device ? "queue=0" : "host";
            var Values = All("Timeline " + Source + @" signal=(\d+)")
                .Cast<Match>().Select(Item => Number(Item, 1)).ToArray();
            Check(Values.Length == Signals &&
                Values.All(Item => Item >= 1 && Item <= 10000),
                "Missing timeline signal set.");
            Steps.AddRange(Enumerable.Repeat("Timeline initial=0", 99));
            foreach (int Value in Values)
            {
                Steps.Add($"Timeline {Source} signal={Value}" +
                    (Device ? " commands=0" : ""));
            }
            if (Poll)
            {
                Steps.Add("Timeline counter=" + Values.Last());
                return "Poll on timeline value succeeded";
            }
            int Index = 0;
            var Targets = All(@"Timeline target=(\d+) observed=(\d+)" + End);
            foreach (Match Item in Targets)
            {
                int Target = Number(Item, 1);
                int Actual = Number(Item, 2);
                Check(Target >= 1 && Target <= 10000,
                    "Unexpected timeline wait threshold.");
                if (Actual != 0)
                {
                    Check(Actual == Target && Index < Signals &&
                        Actual == Values[Index], "Unexpected timeline value.");
                    ++Index;
                }
                Steps.Add($"Timeline target={Target} observed={Actual}");
            }
            Check(Targets.Count == 100 && Index == Signals,
                "Missing timeline wait targets.");
            int Any = One ? 1 : 0;
            Steps.Add($"Timeline host ready={Signals} count=100 any={Any} " +
                "timeout=0");
            return "Wait success";
        }
    }
}
