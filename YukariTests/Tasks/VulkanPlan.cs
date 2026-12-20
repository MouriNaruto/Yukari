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
    // Keep the 80,625 names in the build engine. Passing them as individual
    // MSBuild items would duplicate the entire list in every task's log.
    public sealed class VulkanPlan : Task
    {
        [Required] public string Root { get; set; }
        [Required] public string Revision { get; set; }
        [Required] public string Plan { get; set; }
        [Required] public string[] Extra { get; set; }
        [Output] public string Key { get; set; }

        private const string IndexHash =
            "172A92C1772597DE24FC9CB0A53AF0E63B6BF70E3EDA7F9337D0761A667D4284";
        private const string InputHash =
            "B9704C9BA6252674B110BC38B96C54AFB7151663D1E10CCE17B6FDEF0F7863C8";
        private const string ExtendedHash =
            "09C29366C61FD58CDFD46A79B35B87A2D90E4C7F10F045F9BBE6A269D8CB9D60";

        private static string Digest(IEnumerable<string> Values)
        {
            var Bytes = Encoding.ASCII.GetBytes(string.Join("\n", Values) +
                "\n");
            using (var Hash = SHA256.Create())
            {
                return Files.Hex(Hash.ComputeHash(Bytes));
            }
        }

        private void Expand(List<string> Cases, string[] Lines)
        {
            var Paths = Lines.Where(Line => Line.StartsWith("@"))
                .Select(Line => Line.Substring(1));
            Files.Check(Digest(Paths) == IndexHash, "Wrong CTS sublist index.");
            var Missing = new HashSet<string>(Extra, StringComparer.Ordinal);
            int Next = 1;
            using (var Hash = SHA256.Create())
            {
                foreach (var Name in Paths)
                {
                    ++Next;
                    var Text = File.ReadAllText(Path.Combine(Root, Name))
                        .Replace("\r\n", "\n");
                    var Bytes = Encoding.UTF8.GetBytes(Name + "\n" + Text);
                    Hash.TransformBlock(Bytes, 0, Bytes.Length, Bytes, 0);
                    var Rows = Text.TrimEnd('\n').Split('\n');
                    Missing.ExceptWith(Rows);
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
                                Cases.Add(Rows[Index]);
                            }
                            Previous = Last;
                        }
                    }
                }
                Hash.TransformFinalBlock(Array.Empty<byte>(), 0, 0);
                Files.Check(Files.Hex(Hash.Hash) == InputHash &&
                    Next == Lines.Length && Missing.Count == 0,
                    "Wrong vk-default contents or missing profile cases.");
            }
        }

        public override bool Execute()
        {
            try
            {
                var Lines = File.ReadAllLines(Plan, Encoding.ASCII);
                var Header = Lines[0].Split(' ');
                Files.Check(Header.Length == 3 && Header[0] == Revision &&
                    Header[1] == "80625", "Unexpected Vulkan 1.0 plan.");
                var Cases = new List<string>(80633);
                Expand(Cases, Lines);
                Files.Check(Cases.Count == 80625 &&
                    Digest(Cases) == Header[2].ToUpperInvariant(),
                    "Wrong Vulkan 1.0 membership or order.");
                var Core = Cases.ToArray();
                Cases.AddRange(Extra);
                Files.Check(Cases.Count == 80633 &&
                    Cases.Distinct(StringComparer.Ordinal).Count(
                        ) == Cases.Count &&
                    Digest(Cases) == ExtendedHash, "Wrong extended CTS plan.");
                Key = Guid.NewGuid().ToString("N");
                ((IBuildEngine4)BuildEngine).RegisterTaskObject(Key,
                    new[] { Core, Cases.ToArray() },
                    RegisteredTaskObjectLifetime.Build, false);
                Log.LogMessage(MessageImportance.High,
                    "Verified {0} core cases and {1} additional cases.",
                    Core.Length, Extra.Length);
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
