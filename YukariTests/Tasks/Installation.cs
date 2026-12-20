// SPDX-License-Identifier: MIT

using Microsoft.Build.Framework;
using Microsoft.Build.Utilities;
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.Serialization.Json;
using System.Security.Cryptography;

namespace Yukari.Tests
{
    internal static class Files
    {
        public static void Check(bool Value, string Message)
        {
            if (!Value)
            {
                throw new InvalidDataException(Message);
            }
        }

        public static string Hex(byte[] Bytes)
        {
            return BitConverter.ToString(Bytes).Replace("-", "");
        }

        public static string Hash(string Path)
        {
            using (var Input = File.OpenRead(Path))
            using (var Digest = SHA256.Create())
            {
                return Hex(Digest.ComputeHash(Input));
            }
        }

        public static T Read<T>(string Path)
        {
            using (var Stream = File.OpenRead(Path))
            {
                // Existing manifests were written with the UTF-8 preamble.
                if (Stream.ReadByte() != 0xef || Stream.ReadByte() != 0xbb ||
                    Stream.ReadByte() != 0xbf)
                {
                    Stream.Position = 0;
                }
                return (T)new DataContractJsonSerializer(typeof(T))
                    .ReadObject(Stream);
            }
        }

        public static void Write<T>(string Path, T Value)
        {
            using (var Stream = new FileStream(Path, FileMode.CreateNew,
                FileAccess.Write, FileShare.None))
            {
                new DataContractJsonSerializer(typeof(T))
                    .WriteObject(Stream, Value);
            }
        }

        public static void CheckSpace(string Location, long Minimum = 2L << 30)
        {
            var Drive = new DriveInfo(Path.GetPathRoot(Location));
            Check(Drive.AvailableFreeSpace >= Minimum,
                "Insufficient free space on " + Drive.Name);
        }

        public static void CheckDirectory(string Path)
        {
            Check((File.GetAttributes(Path) & FileAttributes.ReparsePoint) == 0,
                "Unexpected link: " + Path);
        }
    }

    public sealed class CheckTestSpace : Task
    {
        [Required] public string Root { get; set; }

        public override bool Execute()
        {
            try
            {
                Files.CheckSpace(Root, 3L << 30);
                return true;
            }
            catch (Exception Error)
            {
                Log.LogErrorFromException(Error);
                return false;
            }
        }
    }

    // Preserve compatibility with existing, relocatable CTS installations.
    public sealed class Installation : Task
    {
        public sealed class Entry
        {
            public string Path;
            public long Bytes;
            public string Sha256;
        }

        public sealed class Record
        {
            public string Status;
            public string Tag;
            public string Revision;
            public string BinarySha256;
            public string[] DataDirectories;
            public bool? VideoTests;
            public string SourceSha256;
            public string LoaderRevision;
            public string HeadersRevision;
            public string Version;
            public string ArchiveSha256;
            public Entry[] Files;
        }

        [Required] public string Root { get; set; }
        public string Stage { get; set; }
        public string Tag { get; set; }
        public string Revision { get; set; }
        public string Headers { get; set; }
        public string Archive { get; set; }
        public string Python { get; set; }

        private static IEnumerable<string> Enumerate(string DirectoryName)
        {
            Files.CheckDirectory(DirectoryName);
            foreach (var Path in Directory.EnumerateFiles(DirectoryName))
            {
                Files.CheckDirectory(Path);
                yield return Path;
            }
            foreach (var DirectoryPath in Directory.EnumerateDirectories(
                DirectoryName))
            {
                foreach (var Path in Enumerate(DirectoryPath))
                {
                    yield return Path;
                }
            }
        }

        private void Publish(string DirectoryName, string Manifest)
        {
            var Info = new Record();
            if (Tag != null)
            {
                Info.Tag = Tag;
                Info.Revision = Revision;
                Info.BinarySha256 = Files.Hash(Path.Combine(DirectoryName,
                    "deqp-vk.exe"));
                Info.VideoTests = false;
                Info.DataDirectories = Directory.GetDirectories(DirectoryName)
                    .Select(Path.GetFileName).Where(Name => Name != "Licenses")
                    .OrderBy(Name => Name, StringComparer.Ordinal).ToArray();
                Files.Write(Path.Combine(DirectoryName, "BuildResults.json"),
                    new Record { Status = "Built", Tag = Tag,
                        Revision = Revision, BinarySha256 =
                            Info.BinarySha256 });
            }
            else if (Headers != null)
            {
                Info.LoaderRevision = Revision;
                Info.HeadersRevision = Headers;
            }
            else if (Python != null)
            {
                Info.Version = Python;
                Info.ArchiveSha256 = Archive;
            }
            else
            {
                Info.SourceSha256 = Archive;
            }
            Info.Files = Enumerate(DirectoryName)
                .OrderBy(FileName => FileName, StringComparer.Ordinal)
                .Select(FileName => new Entry
                {
                    Path = FileName.Substring(DirectoryName.Length + 1),
                    Bytes = new FileInfo(FileName).Length,
                    Sha256 = Files.Hash(FileName)
                }).ToArray();
            Files.Write(Manifest, Info);
        }

        private void Verify(string DirectoryName, string Manifest)
        {
            var Info = Files.Read<Record>(Manifest);
            var Expected = new HashSet<string>(Enumerate(DirectoryName),
                StringComparer.OrdinalIgnoreCase);
            Files.Check(Expected.Remove(Manifest) && Info.Files.Length > 0,
                "Missing or empty manifest: " + Manifest);
            foreach (var Item in Info.Files)
            {
                var FileName = Path.GetFullPath(Path.Combine(DirectoryName,
                    Item.Path));
                // Remove before opening: reject duplicates, absolute paths,
                // directory escapes and entries not in this installation.
                Files.Check(!Path.IsPathRooted(Item.Path) &&
                    Expected.Remove(FileName) &&
                    new FileInfo(FileName).Length == Item.Bytes &&
                    Files.Hash(FileName) == Item.Sha256,
                    "Missing, duplicate or modified file: " + FileName);
            }
            Files.Check(Expected.Count == 0, "Unlisted file in " +
                DirectoryName);
            if (Tag != null)
            {
                var Build = Files.Read<Record>(Path.Combine(DirectoryName,
                    "BuildResults.json"));
                Files.Check(Info.Tag == Tag && Info.Revision == Revision &&
                    Info.VideoTests == false && Build.Status == "Built" &&
                    Build.Tag == Tag && Build.Revision == Revision &&
                    Info.BinarySha256 == Build.BinarySha256 &&
                    Build.BinarySha256 == Files.Hash(Path.Combine(DirectoryName,
                        "deqp-vk.exe")) &&
                    Info.DataDirectories.Contains("vulkan") &&
                    Info.DataDirectories.Contains("vk-default") &&
                    Info.DataDirectories.All(Name => Info.Files.Any(Item =>
                        Item.Path.StartsWith(Name + "\\",
                            StringComparison.Ordinal))),
                    "Unexpected CTS installation: " + DirectoryName);
            }
            else if (Headers != null)
            {
                Files.Check(Info.LoaderRevision == Revision &&
                    Info.HeadersRevision == Headers &&
                    Info.Files.Any(Item => Item.Path == "vulkan-1.dll"),
                    "Unexpected loader: " + DirectoryName);
            }
            else if (Python != null)
            {
                Files.Check(Info.Version == Python &&
                    Info.ArchiveSha256 == Archive &&
                    Info.Files.Any(Item => Item.Path == "python.exe"),
                    "Unexpected Python interpreter: " + DirectoryName);
                PythonPackage.Verify(DirectoryName, Python);
            }
            else
            {
                Files.Check(Archive != null && Info.SourceSha256 == Archive,
                    "Unexpected source archive: " + DirectoryName);
            }
        }

        public override bool Execute()
        {
            try
            {
                var Location = Path.GetFullPath(Stage ?? Root).TrimEnd('\\');
                Files.CheckSpace(Location);
                var Manifest = Path.Combine(Location, "Manifest.json");
                if (Stage != null)
                {
                    Publish(Location, Manifest);
                }
                Verify(Location, Manifest);
                if (Stage != null)
                {
                    Directory.Move(Location, Root);
                }
                Log.LogMessage(MessageImportance.High,
                    "Verified installation: {0}", Root);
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
