// SPDX-License-Identifier: MIT

using Microsoft.Build.Framework;
using Microsoft.Build.Utilities;
using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Text;

namespace Yukari.Tests
{
    // Exec does not check the free space while a native build is running.
    // Use the same cancellation, disk and process-tree guard for each CTS
    // process. No timer applies to the complete plan.
    public sealed class NativeTool : Task, ICancelableTask
    {
        [Required] public string Tool { get; set; }
        [Required] public string Arguments { get; set; }
        [Required] public string Directory { get; set; }
        [Required] public string LogFile { get; set; }
        public string Developer { get; set; }
        public string Expected { get; set; }
        public int Seconds { get; set; }
        private volatile bool Cancelled;

        public void Cancel()
        {
            Cancelled = true;
        }

        internal static ProcessStartInfo StartInfo(string Tool,
            string Arguments, string Directory, string Temp)
        {
            var Info = new ProcessStartInfo(Tool, Arguments)
            {
                WorkingDirectory = Directory,
                CreateNoWindow = true,
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8,
                StandardErrorEncoding = Encoding.UTF8
            };
            Info.EnvironmentVariables["TEMP"] = Temp;
            Info.EnvironmentVariables["TMP"] = Temp;
            return Info;
        }

        private const int ExitWaitMilliseconds = 5000;

        private static void KillAndWait(Process Target)
        {
            try
            {
                Target.Kill();
            }
            catch (Exception Error) when ((Error is Win32Exception ||
                Error is InvalidOperationException) &&
                Target.WaitForExit(ExitWaitMilliseconds))
            {
                // The process exited between the wait and Kill.
                return;
            }
            Files.Check(Target.WaitForExit(ExitWaitMilliseconds),
                "Process " + Target.Id + " did not exit after termination.");
        }

        private static void Stop(Process Child)
        {
            var Kill = new ProcessStartInfo(Path.Combine(
                Environment.SystemDirectory, "taskkill.exe"),
                "/PID " + Child.Id + " /T /F")
            {
                UseShellExecute = false,
                CreateNoWindow = true
            };
            try
            {
                using (var Killer = Process.Start(Kill))
                {
                    if (!Killer.WaitForExit(ExitWaitMilliseconds))
                    {
                        KillAndWait(Killer);
                        throw new InvalidOperationException(
                            "taskkill did not finish in time.");
                    }
                }
            }
            finally
            {
                if (!Child.WaitForExit(1000))
                {
                    KillAndWait(Child);
                }
            }
        }

        internal static int Run(ProcessStartInfo Info, int Timeout,
            Func<bool> Cancel, out string Output, out string Errors)
        {
            Files.CheckSpace(Info.WorkingDirectory);
            var Timer = Stopwatch.StartNew();
            using (var Child = Process.Start(Info))
            {
                try
                {
                    var Out = Child.StandardOutput.ReadToEndAsync();
                    var Error = Child.StandardError.ReadToEndAsync();
                    while (!Child.WaitForExit(1000))
                    {
                        if (Cancel())
                        {
                            throw new OperationCanceledException();
                        }
                        Files.CheckSpace(Info.WorkingDirectory);
                        if (Timeout > 0 &&
                            Timer.Elapsed.TotalSeconds >= Timeout)
                        {
                            throw new TimeoutException(
                                "Timed out after " + Timeout + " seconds.");
                        }
                    }
                    Output = Out.GetAwaiter().GetResult();
                    Errors = Error.GetAwaiter().GetResult();
                    return Child.ExitCode;
                }
                catch (Exception Failure)
                {
                    if (!Child.WaitForExit(0))
                    {
                        try
                        {
                            Stop(Child);
                        }
                        catch (Exception Error)
                        {
                            throw new AggregateException(
                                Failure.Message + " Failed to stop process " +
                                Child.Id + ": " + Error.Message,
                                Failure,
                                Error);
                        }
                    }
                    throw;
                }
            }
        }

        public override bool Execute()
        {
            try
            {
                var Temp = Path.GetDirectoryName(LogFile);
                System.IO.Directory.CreateDirectory(Temp);
                var Info = StartInfo(Tool, Arguments, Directory, Temp);
                Info.EnvironmentVariables["GIT_TERMINAL_PROMPT"] = "0";
                if (!string.IsNullOrEmpty(Developer))
                {
                    Info.FileName = Path.Combine(Environment.SystemDirectory,
                        "cmd.exe");
                    Info.Arguments = "/d /s /c \"call \"" + Developer +
                        "\" -no_logo -arch=x64 -host_arch=x64 && \"" + Tool +
                        "\" " + Arguments + "\"";
                }
                Log.LogMessage(MessageImportance.High, "{0} {1}",
                    Tool, Arguments);
                int Code = Run(Info, Seconds, () => Cancelled,
                    out var Output, out var Errors);
                File.WriteAllText(LogFile, Output + Errors);
                if (Code != 0 || (Expected != null &&
                    Output.Trim() != Expected))
                {
                    var Text = Output + Errors;
                    Log.LogError("{0} exited with {1}. Expected: {2}\n{3}",
                        Tool, Code, Expected, Text.Substring(
                            Math.Max(Text.Length - 4096, 0)));
                    return false;
                }
                return true;
            }
            catch (Exception Error)
            {
                Log.LogErrorFromException(Error);
                return false;
            }
        }
    }
}
