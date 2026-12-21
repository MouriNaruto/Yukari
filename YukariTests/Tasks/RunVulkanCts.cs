// SPDX-License-Identifier: MIT

using Microsoft.Build.Framework;
using Microsoft.Build.Utilities;
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;

namespace Yukari.Tests
{
    // Run every assigned case: a full mode locally or one matrix job on CI.
    // Each process gets a new ICD, command stream, cache, directory and QPA.
    public sealed class RunVulkanCts : Microsoft.Build.Utilities.Task,
        ICancelableTask
    {
        [Required] public string Mode { get; set; }
        [Required] public string Driver { get; set; }
        [Required] public string Level { get; set; }
        [Required] public string PlanKey { get; set; }
        [Required] public string Source { get; set; }
        [Required] public string Root { get; set; }
        [Required] public string Cts { get; set; }
        [Required] public string Loader { get; set; }
        [Required] public string Revision { get; set; }
        [Required] public string Backend { get; set; }
        [Required] public int Seconds { get; set; }
        [Required] public int Workers { get; set; }
        [Required] public ITaskItem[] Limits { get; set; }
        [Required] public ITaskItem[] Formats { get; set; }
        public string AdapterIndex { get; set; }
        public bool DisableDirectCompute { get; set; }

        internal VulkanScope.Profile Profile;
        internal string Library;
        internal string LoaderFile;
        internal string Executable;
        internal string Manifest;
        internal int Version;
        private string Runs;
        private volatile bool Cancelled;

        [DllImport("shell32.dll", ExactSpelling = true)]
        private static extern bool IsUserAnAdmin();

        public void Cancel()
        {
            Cancelled = true;
        }

        private void Configure()
        {
            Files.Check(Environment.Is64BitProcess && !IsUserAnAdmin(),
                "Use non-elevated x64 MSBuild. An elevated loader ignores " +
                "VK_DRIVER_FILES.");
            Files.Check(Seconds >= 15 && Seconds <= 600 && Workers >= 1 &&
                Workers <= 4, "Invalid process timeout or parallelism.");
            Backend = Backend.ToLowerInvariant();
            if (Backend == "hardware")
            {
                AdapterIndex = uint.Parse(string.IsNullOrEmpty(AdapterIndex) ?
                    "0" : AdapterIndex,
                    CultureInfo.InvariantCulture).ToString(
                        CultureInfo.InvariantCulture);
            }
            else
            {
                Files.Check(Backend == "warp" &&
                    string.IsNullOrEmpty(AdapterIndex),
                    "WARP does not accept an adapter index.");
                AdapterIndex = "";
            }
            var Model = Level == "10_0" ? "4.0" :
                Level == "10_1" ? "4.1" : Level == "11_0" ? "5.0" : null;
            Files.Check(Model != null &&
                (Driver == "Yukari11" || (Driver == "Yukari10" &&
                    Level != "11_0" && !DisableDirectCompute)) &&
                (!DisableDirectCompute || Level != "11_0") &&
                Mode == Driver + "-SM" + Model +
                    (DisableDirectCompute ? "-NoDirectCompute" : ""),
                "Invalid test mode: " + Mode);
            var Binaries = Path.GetFullPath(Path.Combine(Root,
                @"..\Binaries\Release\x64"));
            Library = Path.Combine(Binaries, Driver + ".dll");
            Manifest = Path.Combine(Binaries, Driver + ".json");
            LoaderFile = Path.Combine(Loader, "vulkan-1.dll");
            Executable = Path.Combine(Cts, "deqp-vk.exe");
            var Original = Path.Combine(Source, "..", Driver, Driver + ".json");
            var Json = File.ReadAllText(Manifest).Trim();
            Files.Check(Files.Hash(Manifest) == Files.Hash(Original) &&
                Json.Contains("\"library_path\":\".\\\\" + Driver + ".dll\"") &&
                Json.Contains("\"api_version\":\"1.1.0\""),
                "Unexpected or outdated ICD manifest: " + Manifest);
            var Info = FileVersionInfo.GetVersionInfo(Library);
            Version = (Info.FileMajorPart << 22) | (Info.FileMinorPart << 12) |
                Info.FileBuildPart;
            Runs = Path.Combine(Root, "Runs");
            Directory.CreateDirectory(Runs);
            Files.CheckSpace(Runs, 3L << 30);
            Files.CheckDirectory(Path.Combine(Source, "..", "Output"));
            Files.CheckDirectory(Root);
            Files.CheckDirectory(Runs);
        }

        private ProcessStartInfo CreateProcess(string Name, string Work)
        {
            var Arguments = "--deqp-case=" + Name +
                " --deqp-log-filename=Case.qpa --deqp-vk-library-path=\"" +
                LoaderFile + "\" --deqp-vk-device-id=1 --deqp-archive-dir=\"" +
                Cts + "\"";
            var Info = NativeTool.StartInfo(Executable, Arguments, Work, Work);
            var Variables = Info.EnvironmentVariables;
            foreach (var Key in Variables.Keys.Cast<string>().ToArray())
            {
                if (Key.StartsWith("VK_", StringComparison.OrdinalIgnoreCase) ||
                    Key.StartsWith("YUKARI_",
                        StringComparison.OrdinalIgnoreCase))
                {
                    Variables.Remove(Key);
                }
            }
            Variables["VK_DRIVER_FILES"] = Manifest;
            Variables["VK_LOADER_LAYERS_DISABLE"] = "~all~";
            Variables["VK_LOADER_DEBUG"] = "all";
            Variables["YUKARI_DEBUG"] = "1";
            Variables["YUKARI_BACKEND"] = Backend;
            Variables["YUKARI_ADAPTER_INDEX"] = AdapterIndex;
            Variables["YUKARI_FEATURE_LEVEL"] = Level;
            if (DisableDirectCompute)
            {
                Variables["YUKARI_DISABLE_DIRECTCOMPUTE"] = "1";
            }
            return Info;
        }

        private static bool IsBusy(IOException Error)
        {
            const int SharingViolation = unchecked((int)0x80070020);
            const int LockViolation = unchecked((int)0x80070021);
            const int DirectoryNotEmpty = unchecked((int)0x80070091);
            return Error.HResult == SharingViolation ||
                Error.HResult == LockViolation ||
                Error.HResult == DirectoryNotEmpty;
        }

        private void DeleteRun(string Work)
        {
            // Recheck the directory on each attempt. Earlier deletes may
            // have succeeded, and another run may be active beside this one.
            Files.CheckDirectory(Runs);
            Files.CheckDirectory(Work);
            foreach (var Entry in Directory.EnumerateFileSystemEntries(Work))
            {
                Files.CheckDirectory(Entry);
                string Item = Path.GetFileName(Entry);
                Files.Check(Item == "Case.qpa" || Item == "shadercache.bin",
                    "Unexpected CTS file: " + Entry);
                File.Delete(Entry);
            }
            Directory.Delete(Work);
        }

        private void CleanUp(
            string Name,
            string Work)
        {
            for (int DelayMilliseconds = 32; ; DelayMilliseconds *= 2)
            {
                try
                {
                    DeleteRun(Work);
                    return;
                }
                catch (IOException Error) when (!Cancelled &&
                    DelayMilliseconds <= 1024 && IsBusy(Error))
                {
                    Thread.Sleep(DelayMilliseconds);
                }
                catch (Exception Error) when (Error is IOException ||
                    Error is UnauthorizedAccessException ||
                    Error is InvalidDataException ||
                    Error is System.Security.SecurityException)
                {
                    // Fail the task without replacing the original CTS result.
                    Log.LogError(
                        "{0} {1}: Failed to clean up {2} (0x{3:X8}): {4}",
                        Mode, Name, Work, Error.HResult, Error.Message);
                    return;
                }
            }
        }

        private string Run(string Name)
        {
            Files.CheckDirectory(Runs);
            var Work = Path.Combine(Runs, "MSBuild-" + Driver + "-" +
                Guid.NewGuid().ToString("N"));
            Files.Check(!Directory.Exists(Work), "Existing CTS run: " + Work);
            Directory.CreateDirectory(Work);
            try
            {
                var Info = CreateProcess(Name, Work);
                int Code = NativeTool.Run(Info, Seconds, () => Cancelled,
                    out _, out var Trace);
                var PathName = Path.Combine(Work, "Case.qpa");
                if (Code < 0 || !File.Exists(PathName))
                {
                    string Fatal = Regex.Match(Trace,
                        @"(?m)^FATAL ERROR: [^\r\n]+").Value;
                    string Status = Code == -1 && Fatal.Length != 0 &&
                        !Trace.Contains("vkCreateDevice queues=") ?
                        "StartupFailed" : Code < 0 ? "ProcessException" :
                        "NoCaseResult";
                    return Status + " (exit 0x" + Code.ToString("X8") + ") " +
                        Fatal;
                }
                try
                {
                    var Case = new Evidence(this, Name, Trace);
                    return Case.Verify(File.ReadAllText(PathName), Code);
                }
                catch (Exception Error) when (!(Error is OutOfMemoryException))
                {
                    return "Incomplete: " + Error.Message;
                }
            }
            catch (TimeoutException Error)
            {
                return "Aborted: " + Error.Message;
            }
            finally
            {
                CleanUp(Name, Work);
            }
        }

        public override bool Execute()
        {
            try
            {
                Configure();
                var Engine = (IBuildEngine4)BuildEngine;
                var Plans = (Dictionary<string, VulkanScope.Profile>)Engine
                    .GetRegisteredTaskObject(PlanKey,
                        RegisteredTaskObjectLifetime.Build);
                Profile = Plans[Level];
                var Cases = Profile.Cases;
                var Remaining = new HashSet<string>(Cases,
                    StringComparer.Ordinal);
                var Inputs = new[] { Library, Manifest, Executable, LoaderFile,
                    Path.Combine(Source, "Vulkan10.plan"),
                    Path.Combine(Cts, "Manifest.json"),
                    Path.Combine(Cts, "BuildResults.json"),
                    Path.Combine(Loader, "Manifest.json") }
                    .ToDictionary(PathName => PathName, Files.Hash);
                int Failed = 0;
                Log.LogMessage(MessageImportance.High,
                    "{0} Direct: {1} cases on {2}", Mode, Cases.Length,
                        Backend);
                var Options = new ParallelOptions { MaxDegreeOfParallelism =
                    Workers };
                Parallel.ForEach(Cases, Options, Name =>
                {
                    if (Cancelled)
                    {
                        throw new OperationCanceledException();
                    }
                    var Failure = Run(Name);
                    lock (Remaining)
                    {
                        Files.Check(Remaining.Remove(Name),
                            "Repeated or unexpected test: " + Name);
                        if (Failure != null)
                        {
                            ++Failed;
                            Log.LogMessage(MessageImportance.High,
                                "{0} {1}: {2}", Mode, Name, Failure);
                        }
                        int Done = Cases.Length - Remaining.Count;
                        if (Remaining.Count == 0 || Done % 256 == 0)
                        {
                            Log.LogMessage(MessageImportance.High,
                                "{0}: {1} passed, {2} non-pass, {3}/{4} run",
                                Mode, Done - Failed, Failed, Done,
                                    Cases.Length);
                        }
                    }
                });
                Files.Check(!Cancelled && Remaining.Count == 0,
                    "Incomplete test mode: " + Mode);
                foreach (var Input in Inputs)
                {
                    Files.Check(Files.Hash(Input.Key) == Input.Value,
                        "Input changed during execution: " + Input.Key);
                }
                Files.Check(Failed == 0,
                    Mode + ": " + Failed + " CTS cases did not pass.");
                return !Log.HasLoggedErrors;
            }
            catch (Exception Error)
            {
                Log.LogError("{0}: {1}", Mode,
                    Error.GetBaseException().Message);
                return false;
            }
        }
    }
}
