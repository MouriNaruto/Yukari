// SPDX-License-Identifier: MIT

using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using System.Xml;
using static Yukari.Tests.Files;

namespace Yukari.Tests
{
    // A Pass must belong to this process, driver, adapter and profile. The
    // original comparison in the QPA is necessary but not sufficient.
    internal sealed partial class Evidence
    {
        private readonly RunVulkanCts Test;
        private readonly string Name;
        private readonly string Text;
        private readonly string Api;
        private readonly string Prefix;
        private readonly string Model;
        private bool Points;
        private bool CheckCompute;
        private bool EmptyIndirect;
        private XmlElement Node;
        private string Profile => (Points ? "vs_" : "cs_") + Model;
        private string Worker => (Points ? "gs_" : "cs_") + Model;
        private string Storage => Points ? "point" : "raw";
        private string Command => Points ? "DrawInstanced" : "Dispatch";
        private string Event => Api + "_QUERY_EVENT complete";
        private string Readback => Api + " " + Storage + " readback bytes=";
        private string Leaf => Name.Substring(Name.LastIndexOf('.') + 1);
        private const string End = @"\r?$";
        private const string Next = @"\r?\n";
        private const string Core12Features =
            @"Vulkan 1\.2 features imageless=1 uniform=1 subgroup=1 " +
            "layouts=1 reset=1 timeline=1 broadcast=1";

        internal Evidence(RunVulkanCts Test, string Name, string Trace)
        {
            this.Test = Test;
            this.Name = Name;
            Text = Trace;
            Api = "D3D" + Test.Driver.Substring(6);
            Prefix = @"(?m)^\[" + Api + @"\] ";
            Model = Test.Level == "11_0" ? "5_0" :
                Test.Level == "10_1" ? "4_1" : "4_0";
        }

        private static int Number(Match Item, int Index)
        {
            return int.Parse(Item.Groups[Index].Value,
                CultureInfo.InvariantCulture);
        }

        private bool Is(string Pattern) => Regex.IsMatch(Name, Pattern);
        private bool Starts(string Group) => Name.StartsWith("dEQP-VK." + Group,
            StringComparison.Ordinal);
        private bool Has(string Pattern) => Regex.IsMatch(Text, Prefix +
            Pattern);
        private bool Line(string Pattern) => Has(Pattern + End);
        private Match Find(string Pattern) => Regex.Match(Text, Prefix +
            Pattern);
        private MatchCollection All(string Pattern) =>
            Regex.Matches(Text, Prefix + Pattern);
        private int Count(string Pattern) => All(Pattern).Count;
        private int Draws => Count(Api + " draw vertices=") - Swizzles;
        private int Swizzles => Count("BGRA transfer swizzle");
        private int Blits => Count(Api + " blit vertices=3 instances=1 ");
        private int ImageReads => Count(Api + " image read format=");
        private int ImageUploads => Count(Api + " image upload format=");
        private int Samples => Count("Sample slot=");
        private int Uniforms => Count("Uniform slot=");
        private int VertexShaders => Count("Graphics profile=vs_" + Model +
            " verified");
        private int PixelShaders => Count("Graphics profile=ps_" + Model +
            " verified");
        private int Completions => Count(Event);
        private int Dispatches => Count("Dispatch groups=");
        private int VertexDispatches => Count("DrawInstanced groups=");
        private int StorageReads => Count(Readback + @"[1-9]\d*");
        private int Shaders => Count("Compute profile=" + Profile +
            " verified local=");
        private int StorageShaders => Count("Compute profile=" + Profile +
            " verified local=.+ storage=1");
        private int Copies => Count(Api + " CopySubresourceRegion bytes=");
        private int Readbacks => Count(Api + @" staging readback bytes=\d+");

        private string ReadResult(string Qpa)
        {
            var Blocks = Regex.Matches(Qpa,
                @"(?ms)^#beginTestCaseResult ([^\r\n]+)\r?\n(.*?)^#endTestCaseResult\r?$");
            Check(Blocks.Count == 1 && Blocks[0].Groups[1].Value == Name &&
                Regex.Matches(Qpa, "(?m)^#beginTestCaseResult ").Count == 1 &&
                Regex.Matches(Qpa, @"(?m)^#endTestCaseResult\r?$").Count == 1,
                "Expected one complete QPA case.");
            var Document = new XmlDocument { XmlResolver = null };
            Document.LoadXml(Blocks[0].Groups[2].Value.Trim());
            Node = Document.DocumentElement;
            Check(Node.Name == "TestCaseResult" &&
                Node.GetAttribute("CasePath") == Name &&
                Node.SelectNodes("Result").Count == 1, "Unexpected QPA XML.");
            var Result = (XmlElement)Node.SelectSingleNode("Result");
            string Status = Result.GetAttribute("StatusCode");
            Check(Status.Length != 0, "Missing QPA status.");
            if (Status == "Pass")
            {
                return null;
            }
            // Preserve the original status even if the process also failed.
            // A generic Result of "Fail" often has the reason in a Text node.
            string Detail = Messages.LastOrDefault() ?? "";
            Detail = Regex.Replace(Detail, @"\s+", " ").Trim();
            if (Detail.Length > 512)
            {
                Detail = Detail.Substring(0, 512);
            }
            var Error = Regex.Match(Text, @"error X\d+: [^\r\n]+");
            string Diagnostic = Error.Value;
            if (Diagnostic.StartsWith("error X3129:", StringComparison.Ordinal))
            {
                // /WX reports a wrapper first. Keep the underlying diagnostic
                // from this compilation, not a later retry or shader.
                int Start = Error.Index + Error.Length;
                int Stop = Text.IndexOf("\n[", Start, StringComparison.Ordinal);
                int Length = (Stop < 0 ? Text.Length : Stop) - Start;
                string Block = Text.Substring(Start, Math.Min(Length, 4096));
                var Cause = Regex.Match(Block,
                    @"(?:error|warning) X(?!3129:)\d+: [^\r\n]{1,512}");
                if (Cause.Success)
                {
                    Diagnostic += "; " + Cause.Value;
                }
            }
            if (Diagnostic.Length == 0 && (Status == "DeviceLost" ||
                Detail.Contains("VK_ERROR_FEATURE_NOT_PRESENT") ||
                Result.InnerText.Contains("VK_ERROR_FEATURE_NOT_PRESENT")))
            {
                // Keep only a driver diagnostic, never an arbitrary tail
                // of the loader log, and never change the original status.
                var Rejections = All(@"(Unsupported buffer bytes=|" +
                    @"Unsupported image view format=|Layout mismatch mip=|" +
                    @"SPIR-V translation rejected: |Graphics SPIR-V " +
                    @"rejected: |Command recording rejected: )[^\r\n]{1,256}");
                if (Rejections.Count > 0)
                {
                    Diagnostic = Rejections[Rejections.Count - 1].Value;
                }
                else if (Status == "DeviceLost")
                {
                    Diagnostic = Find(@"Command failed type=\d+ result=-?\d+")
                        .Value;
                }
            }
            return (Status + ": " + Result.InnerText + " " + Detail + " " +
                Diagnostic).TrimEnd();
        }

        private string[] Modules(string Stage)
        {
            return All("Module " + Stage + @" ([^\r\n]+)").Cast<Match>()
                .Select(Item => Item.Groups[1].Value)
                .Distinct(StringComparer.OrdinalIgnoreCase).ToArray();
        }

        private void CheckAdapter(string Qpa, int Native)
        {
            var Adapters = All("Adapter type=" + Test.Backend +
                @" vendor=0x[0-9A-F]+ device=0x[0-9A-F]+ luid=[0-9A-F:]+ " +
                @"compute=1 name=([^\r\n]+)\r?$");
            Check(Adapters.Count == Native && Adapters.Count ==
                Regex.Matches(Text, @"(?m)^\[D3D1[01]\] Adapter type=").Count &&
                Adapters.Cast<Match>().All(Item =>
                    Item.Value == Adapters[0].Value),
                "Missing or inconsistent DXGI adapter.");
            var Session = Regex.Match(Qpa,
                @"(?m)^#sessionInfo vendorID (0x[\da-f]+)\r?\n" +
                @"#sessionInfo deviceID (0x[\da-f]+)\r?$");
            Check(Session.Success, "Missing QPA vendor or device.");
            string Id = string.Format(CultureInfo.InvariantCulture,
                "vendor=0x{0:X4} device=0x{1:X4}",
                Convert.ToUInt32(Session.Groups[1].Value, 16),
                Convert.ToUInt32(Session.Groups[2].Value, 16));
            var Label = "Yukari for Direct3D " + Test.Driver.Substring(6) +
                " (";
            const string Suffix = ", NOT CONFORMANT)";
            var Encoding = new UTF8Encoding(false, true);
            var Bytes = Encoding.GetBytes(Adapters[0].Groups[1].Value);
            int Length = 255 - Label.Length - Suffix.Length;
            if (Bytes.Length > Length)
            {
                while ((Bytes[Length] & 0xc0) == 0x80) { --Length; }
            }
            var Names = Regex.Matches(Qpa,
                @"(?m)^#sessionInfo deviceName ([^\r\n]+)");
            string Expected = Label + Encoding.GetString(Bytes, 0,
                Math.Min(Length, Bytes.Length)) + Suffix;
            Check(Adapters[0].Value.Contains(Id) && Names.Count == 1 &&
                Names[0].Groups[1].Value == Expected &&
                Regex.IsMatch(Qpa, "(?m)^#sessionInfo releaseName " +
                    Test.Revision + End), "Unexpected QPA session identity.");
        }

        private void CheckProfile(int Native)
        {
            Points = Api == "D3D10";
            if (Model == "5_0")
            {
                Check(!Points && !Test.DisableDirectCompute &&
                    !Has(@"DirectCompute 4\.x "), "Downlevel path at FL11_0.");
            }
            else if (!Points)
            {
                var Probes =
                    All(@"DirectCompute 4\.x supported=([01]) disabled=" +
                    (Test.DisableDirectCompute ? "1" : "0") + End);
                Check(Probes.Count == Native && Probes.Cast<Match>().All(Item =>
                    Item.Value == Probes[0].Value),
                        "Missing CS4 capability probe.");
                Points = Test.DisableDirectCompute ||
                    Probes[0].Groups[1].Value == "0";
                Check(Test.Backend != "warp" ||
                    Points == Test.DisableDirectCompute,
                    "Point fallback cannot cover the WARP DirectCompute mode.");
            }
            var Mode = Points ? "independent-vertices" : "direct-compute";
            var Wrong = Points ? @"Dispatch groups=|\w+ raw readback|DXBC cs_" :
                @"DrawInstanced groups=|\w+ (point readback|scatter GS)";
            Check(Count("Compute mode=") == Native &&
                Count("Compute mode=" + Mode + End) == Native &&
                !Has("(?:" + Wrong + "|Compute profile=(?!" + Profile +
                    " )|(?:Graphics profile=|DXBC )(?![vcgp]s_" + Model +
                        " ))"),
                "Unexpected compute path or shader profile.");
        }

        private void CheckDevice(string Qpa)
        {
            Check(Text.Contains("vkCreateInstance layer callstack setup to:") &&
                Text.Contains("vkCreateDevice layer callstack setup to:") &&
                !Regex.IsMatch(Text, @"Loading layer library|Insert(?:ed)? " +
                    "(?:instance|device) layer|FATAL ERROR:|" +
                    @"\[CTS-(INSTANCE10|PROPERTIES2)\]",
                        RegexOptions.IgnoreCase),
                "Missing original loader chain or unexpected Vulkan layer.");
            var ModulesExpected = new HashSet<string>(new[] { Test.Executable,
                Test.LoaderFile, Test.Library },
                    StringComparer.OrdinalIgnoreCase);
            Check(ModulesExpected.SetEquals(Modules("instance")) &&
                ModulesExpected.SetEquals(Modules("device")),
                    "Wrong Vulkan modules.");
            int Instances = Count(@"vkCreateInstance api=1\.2 ");
            int Devices = Count("vkCreateDevice queues=");
            int Native = Instances + Devices;
            var Selection = Test.Backend == "warp" ? "warp" :
                "hardware index=" + Test.AdapterIndex;
            var Entry = Api + "CreateDevice" +
                (Model == "4_1" && Api == "D3D10" ? "1" : "");
            var Level = Model == "5_0" ? "0xB000" :
                Model == "4_1" ? "0xA100" : "0xA000";
            bool Enumerated = Has("vkEnumeratePhysicalDevices count=1");
            bool Rejected = Has("Adapter selection failed:");
            int Selections = Count("Selected " + Selection + End);
            int Creates = Count("D3D1[01]CreateDevice");
            int Matched = Count(Entry + " requested=" + Level +
                " actual=" + Level + End);
            Check(Instances > 0 && Devices > 0 && Enumerated && !Rejected &&
                Selections == Instances && Creates == Native &&
                Matched == Native,
                $"Unverified adapter or feature level: instances={Instances} " +
                $"devices={Devices} enumerated={Enumerated} " +
                $"rejected={Rejected} selected={Selections} " +
                $"native={Creates} matched={Matched} " +
                $"expected={Entry}/{Level}.");
            Check(Regex.Match(Text, "vkCreateInstance: applicationName: " +
                "\"deqp\".*apiVersion: ([0-9.]+)").Groups[1].Value == "1.4.0" &&
                Line(@"vkGetPhysicalDeviceProperties2 core api=1\.2\.0") &&
                Line("vkGetPhysicalDeviceFeatures2 core") &&
                Line(Core12Features),
                "Missing original CTS request or Vulkan 1.2 core queries.");
            CheckAdapter(Qpa, Native);
            CheckProfile(Native);
            var Compilers = Modules("compiler");
            if (Compilers.Length > 0 || Shaders + VertexShaders +
                PixelShaders > 0)
            {
                var Paths = new[] { Environment.SystemDirectory,
                    Path.GetDirectoryName(Test.Library) };
                var Allowed = Paths.SelectMany(Directory => new[] {
                    Path.Combine(Directory, "D3DCompiler_47.dll"),
                    Path.Combine(Directory, "D3DCompiler_43.dll") });
                Check(Compilers.Length == 1 && Allowed.Contains(Compilers[0],
                    StringComparer.OrdinalIgnoreCase),
                        "Unexpected shader compiler.");
            }
            Check(Count("DXGI Present hr=") ==
                Count("DXGI Present hr=0x00000000" + End),
                "Not all DXGI presents returned S_OK.");
        }

        internal string Verify(string Qpa, int ExitCode)
        {
            var Failure = ReadResult(Qpa);
            if (Failure != null)
            {
                return Failure + " (exit " + ExitCode + ")";
            }
            Check(ExitCode == 0, "QPA Pass with exit code " + ExitCode);
            CheckDevice(Qpa);
            CheckProperties();
            CheckCore11();
            CheckCore12();
            CheckTransfers();
            CheckGraphics();
            CheckWork();
            return null;
        }
    }
}
