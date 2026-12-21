// SPDX-License-Identifier: MIT

using Microsoft.Build.Framework;
using Microsoft.Build.Utilities;
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;

namespace Yukari.Tests
{
    // Generate every plan in memory. Do not expose a replaceable case list
    // or duplicate tens of thousands of MSBuild items in every task's log.
    public sealed class VulkanPlan : Task
    {
        [Required] public string Root { get; set; }
        [Required] public string Revision { get; set; }
        [Required] public string Plan { get; set; }
        [Required] public string DriverSource { get; set; }
        [Required] public ITaskItem[] Extensions { get; set; }
        [Required] public ITaskItem[] Groups { get; set; }
        [Output] public string Key { get; set; }
        [Output] public string[] SourceFiles { get; set; }
        [Output] public string[] Checksums { get; set; }

        private const string IndexHash =
            "172A92C1772597DE24FC9CB0A53AF0E63B6BF70E3EDA7F9337D0761A667D4284";
        private const string InputHash =
            "B9704C9BA6252674B110BC38B96C54AFB7151663D1E10CCE17B6FDEF0F7863C8";
        private const string FloorHash =
            "B61B4FB68D2EE1644347F529B4F16DE96ED35E36D51B0EAD769A4E498798178A";

        private static string Digest(IEnumerable<string> Values)
        {
            var Bytes = Encoding.ASCII.GetBytes(string.Join("\n", Values) +
                "\n");
            using (var Hash = SHA256.Create())
            {
                return Files.Hex(Hash.ComputeHash(Bytes));
            }
        }

        private Dictionary<string, VulkanScope.Profile> Generate(
            string[] Lines, VulkanScope Scope)
        {
            var Paths = Lines.Where(Line => Line.StartsWith("@"))
                .Select(Line => Line.Substring(1));
            Files.Check(Digest(Paths) == IndexHash,
                "Wrong CTS sublist index.");
            var Rules = Scope.Groups(Groups);
            var ByList = Rules.GroupBy(Rule => Rule.List).ToDictionary(
                Group => Group.Key, Group => Group.ToArray());
            var Floor = new HashSet<string>(StringComparer.Ordinal);
            var Cases = new List<string>();
            var Extra = new List<KeyValuePair<string, int>>();
            int Next = 1;
            int Total = 0;
            using (var Hash = SHA256.Create())
            {
                foreach (var Name in Paths)
                {
                    Files.Check(Lines[Next++] == "@" + Name,
                        "Unexpected CTS sublist: " + Name);
                    var Text = File.ReadAllText(Path.Combine(Root, Name))
                        .Replace("\r\n", "\n");
                    var Bytes = Encoding.UTF8.GetBytes(Name + "\n" + Text);
                    Hash.TransformBlock(Bytes, 0, Bytes.Length, Bytes, 0);
                    var Rows = Text.TrimEnd('\n').Split('\n');
                    Total += Rows.Length;
                    int Previous = 0;
                    while (Next < Lines.Length && !Lines[Next].StartsWith("@"))
                    {
                        foreach (var Token in Lines[Next++].Split(' '))
                        {
                            Files.Check(Regex.IsMatch(Token,
                                @"^[1-9]\d*(-[1-9]\d*)?$"),
                                    "Invalid CTS range.");
                            var Bounds = Token.Split('-');
                            int First = int.Parse(Bounds[0]);
                            int Last = int.Parse(Bounds[Bounds.Length - 1]);
                            Files.Check(Previous < First && First <= Last &&
                                Last <= Rows.Length, "Invalid range in " +
                                    Name);
                            for (int Index = First - 1; Index < Last; ++Index)
                            {
                                Files.Check(Floor.Add(Rows[Index]),
                                    "Duplicate core case: " + Rows[Index]);
                                Cases.Add(Rows[Index]);
                            }
                            Previous = Last;
                        }
                    }
                    if (ByList.TryGetValue(Name, out var Applicable))
                    {
                        Extra.AddRange(Scope.Select(Rows, Applicable, Floor));
                    }
                }
                Hash.TransformFinalBlock(Array.Empty<byte>(), 0, 0);
                Files.Check(Files.Hex(Hash.Hash) == InputHash &&
                    Next == Lines.Length && Total == 3214543,
                    "Wrong vk-default contents.");
            }
            Files.Check(Cases.Count == 80625 && Digest(Cases) == FloorHash,
                "Wrong Vulkan 1.0 floor membership or order.");
            foreach (var Rule in Rules)
            {
                Rule.Verify();
                Log.LogMessage(MessageImportance.Low, "{0}: {1} registrations",
                    Rule.Prefix, Rule.Count);
            }
            var Digests = new List<string>();
            VulkanScope.Profile Profile(int Mask, string Model)
            {
                var Additions = Extra.Where(Item => (Item.Value & Mask) != 0)
                    .Select(Item => Item.Key);
                var Names = Cases.Concat(Additions).ToArray();
                var Unique = new HashSet<string>(Names,
                    StringComparer.Ordinal);
                Files.Check(Names.Length > Cases.Count &&
                    Unique.Count == Names.Length,
                    "Missing additions or duplicate cases: " + Model);
                var Hash = Digest(Names);
                Digests.Add(Model + "=" + Hash);
                Log.LogMessage(MessageImportance.High,
                    "{0}: {1} core + {2} additional = {3} CTS cases; " +
                    "SHA256 {4}", Model, Cases.Count,
                    Names.Length - Cases.Count, Names.Length, Hash);
                return new VulkanScope.Profile(Scope, Mask, Names);
            }
            var Plans = new Dictionary<string, VulkanScope.Profile>
            {
                ["10_0"] = Profile(VulkanScope.SM40, "SM4.0"),
                ["10_1"] = Profile(VulkanScope.SM41, "SM4.1"),
                ["11_0"] = Profile(VulkanScope.SM50, "SM5.0")
            };
            Checksums = Digests.ToArray();
            return Plans;
        }

        public override bool Execute()
        {
            try
            {
                var Lines = File.ReadAllLines(Plan, Encoding.ASCII);
                var Header = Lines[0].Split(' ');
                Files.Check(Header.Length == 3 && Header[0] == Revision &&
                    Header[1] == "80625" &&
                    Header[2].ToUpperInvariant() == FloorHash,
                    "Unexpected Vulkan 1.0 floor.");
                var Scope = new VulkanScope(DriverSource, Extensions);
                Log.LogMessage(MessageImportance.High,
                    "Vulkan 1.0 + ICD extensions: {0}", Scope.Description);
                var Plans = Generate(Lines, Scope);
                SourceFiles = Scope.SourceFiles.ToArray();
                Key = Guid.NewGuid().ToString("N");
                ((IBuildEngine4)BuildEngine).RegisterTaskObject(Key, Plans,
                    RegisteredTaskObjectLifetime.Build, false);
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
