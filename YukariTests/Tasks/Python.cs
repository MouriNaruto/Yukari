// SPDX-License-Identifier: MIT

using System;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.Cryptography.X509Certificates;

namespace Yukari.Tests
{
    // The upstream CMake build runs the embedded interpreter. Verify its
    // Authenticode signatures and isolation before executing any build step.
    internal static class PythonPackage
    {
        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        private struct SignedFile
        {
            public uint Size;
            public string Path;
            public IntPtr Handle;
            public IntPtr Subject;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct TrustData
        {
            public uint Size;
            public IntPtr Policy;
            public IntPtr Dialog;
            public uint Ui;
            public uint Revocation;
            public uint Choice;
            public IntPtr File;
            public uint Action;
            public IntPtr State;
            public IntPtr Url;
            public uint Flags;
            public uint Context;
            public IntPtr Signature;
        }

        [DllImport("wintrust.dll", ExactSpelling = true)]
        private static extern int WinVerifyTrust(IntPtr Window,
            ref Guid Action, ref TrustData Data);

        private static void VerifySignature(string Path)
        {
            var Action = new Guid("00AAC56B-CD44-11D0-8CC2-00C04FC295EE");
            var File = new SignedFile
            {
                Size = (uint)Marshal.SizeOf<SignedFile>(),
                Path = Path
            };
            var Data = new TrustData
            {
                Size = (uint)Marshal.SizeOf<TrustData>(),
                Ui = 2, // WTD_UI_NONE
                Choice = 1, // WTD_CHOICE_FILE
                Flags = 0x1000, // WTD_CACHE_ONLY_URL_RETRIEVAL
                File = Marshal.AllocHGlobal((int)File.Size)
            };
            try
            {
                Marshal.StructureToPtr(File, Data.File, false);
                Files.Check(WinVerifyTrust(new IntPtr(-1), ref Action,
                    ref Data) == 0, "Invalid Authenticode signature: " + Path);
            }
            finally
            {
                Marshal.DestroyStructure<SignedFile>(Data.File);
                Marshal.FreeHGlobal(Data.File);
            }
            using (var Certificate = X509Certificate.CreateFromSignedFile(Path))
            using (var Signer = new X509Certificate2(Certificate))
            {
                Files.Check(Signer.GetNameInfo(X509NameType.SimpleName, false)
                    == "Python Software Foundation", "Unexpected signer: " +
                        Path);
            }
        }

        public static void Verify(string Directory, string Version)
        {
            var Exe = Path.Combine(Directory, "python.exe");
            VerifySignature(Exe);
            VerifySignature(Path.Combine(Directory, "python313.dll"));
            var Paths = File.ReadAllLines(Path.Combine(Directory,
                "python313._pth")).Select(Line => Line.Trim())
                .Where(Line => Line.Length > 0 && !Line.StartsWith("#"));
            Files.Check(Paths.SequenceEqual(new[] { "python313.zip", "." }) &&
                !System.IO.Directory.Exists(Path.Combine(Directory, "pip")),
                "Unexpected Python search path.");
            var Info = NativeTool.StartInfo(Exe, "-B -VV", Directory,
                Directory);
            Files.Check(NativeTool.Run(Info, 60, () => false,
                out var Output, out var Errors) == 0 &&
                Output.StartsWith("Python " + Version + " ",
                    StringComparison.Ordinal) && Output.Contains("64 bit"),
                "Unexpected Python interpreter: " + Output + Errors);
        }
    }
}
