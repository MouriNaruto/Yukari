// SPDX-License-Identifier: MIT

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using static Yukari.Tests.Files;

namespace Yukari.Tests
{
    internal sealed partial class Evidence
    {
        private const string UnsupportedImage = " result=-11 empty=1";

        private void CheckPromotedImage(int Format)
        {
            int Tiling = Name.Contains(".linear.") ? 1 : 0;
            string Marker = $"[{Api}] Image format2 handle=0 ";
            string Query = $"{Marker}format={Format} type=1 tiling={Tiling} " +
                "usage=";
            // The factory iterates all integers up to the combined create
            // mask, including gaps below DISJOINT, not just its subsets.
            const int Transient = 64;
            const int ColorOrDepth = 16 | 32;
            const int Attachments = ColorOrDepth | Transient | 128;
            const int CreateMask = 31 | 512;
            // Consume the 72,352 records without retaining a Match per call.
            using var Reader = new StringReader(Text);
            string NextQuery()
            {
                string Record;
                do
                {
                    Record = Reader.ReadLine();
                }
                while (Record != null &&
                    !Record.StartsWith(Marker, StringComparison.Ordinal));
                return Record;
            }
            for (int Usage = 1; Usage <= 255; ++Usage)
            {
                if ((Usage & Transient) != 0 &&
                    ((Usage & ~Attachments) != 0 ||
                    (Usage & ColorOrDepth) == 0))
                {
                    continue;
                }
                string Start = Query + Usage + " flags=";
                for (int Flags = 0; Flags <= CreateMask; ++Flags)
                {
                    string Expected = Start + Flags + UnsupportedImage;
                    Check(NextQuery() == Expected,
                        "Missing or unexpected image query: " + Expected);
                }
            }
            Check(Node["Result"].InnerText ==
                "Querying image format properties succeeded" &&
                NextQuery() == null,
                "Incomplete image comparison or unexpected extra queries.");
        }

        private void CheckExtendedUsage()
        {
            var Case = Test.Profile.ImageQueries[Leaf];
            bool Second = Name.Contains(".image_format_properties2.");
            var Expected = new List<string>();
            void Query(
                int Format,
                int Flags,
                bool Supported)
            {
                string Input = $"tiling={Case.Tiling} usage={Case.Usage} " +
                    $"flags={Flags}";
                string Limits = !Supported ? "result=-11 levels=0 layers=0" :
                    Case.Tiling == 0 ? "result=0 levels=13 layers=256" :
                    "result=0 levels=1 layers=1";
                Expected.Add($"Image query format={Format} {Input} {Limits}");
                if (Second)
                {
                    Expected.Add($"Image format2 handle=0 format={Format} " +
                        $"type=1 {Input}" + (Supported ? " result=0 empty=0" :
                            UnsupportedImage));
                }
            }
            for (int I = 0; I < Case.Views.Length; ++I)
            {
                Query(Case.Views[I], 0, I == Case.Views.Length - 1);
            }
            const int Mutable = 8;
            const int Extended = 256;
            Query(Case.Format, Mutable | Extended, true);
            Check(Node["Result"].InnerText == "Pass" &&
                Sequence("Image query |Image format2 ", Expected),
                "Incorrect compatible view or extended image queries.");
        }

        private void CheckExternalQueries()
        {
            var Parts = Name.Split('.');
            string Kind = Parts[3];
            int Handle = Parts[4] switch
            {
                "opaque_fd" => 1,
                "opaque_win32" => 2,
                "opaque_win32_kmt" => 4,
                "sync_fd" when Kind == "fence" => 8,
                "sync_fd" when Kind == "semaphore" => 16,
                _ => throw new InvalidOperationException(
                    "Unexpected external handle type.")
            };
            const string None = " features=0 export=0 compatible=0";
            var Queries = new List<string>();
            if (Kind == "fence" || Kind == "semaphore")
            {
                string Type = Kind != "semaphore" ? "" :
                    Leaf == "info_timeline" ? " type=1" : " type=0";
                Queries.Add($"External {Kind} handle={Handle}" + Type + None);
            }
            else if (Parts[6] == "buffer")
            {
                for (int Usage = 1; Usage <= 256; Usage <<= 1)
                {
                    Queries.Add($"External buffer handle={Handle} flags=0 " +
                        $"usage={Usage}" + None);
                }
            }
            else
            {
                // No sparse binding. Test both allocation labels with the
                // same queries; neither case imports or exports memory.
                int[] Usages = { 1, 2, 4, 8, 16, 32, 80, 96, 192, 128 };
                foreach (int Flags in new[] { 0, 8, 16 })
                {
                    foreach (int Usage in Usages)
                    {
                        int Format = (Usage & 32) != 0 ? 124 : 37;
                        Queries.Add($"Image format2 handle={Handle} " +
                            $"format={Format} type=1 tiling=0 usage={Usage} " +
                            $"flags={Flags}" + UnsupportedImage);
                    }
                }
            }
            string Resource = Kind == "memory" ? Parts[6] : Kind;
            string Title = char.ToUpperInvariant(Resource[0]) +
                Resource.Substring(1);
            string Table = "VkExternal" + Title +
                (Resource == "image" ? "Format" : "") + "Properties = {";
            string Features = Resource == "buffer" ? "Memory" : Title;
            string[] Fields = { "external" + Features + "Features",
                "exportFromImportedHandleTypes", "compatibleHandleTypes" };
            var Reports = Messages.Where(Item => Item.StartsWith(Table,
                StringComparison.Ordinal)).ToArray();
            Check(Node["Result"].InnerText == "Pass" &&
                Reports.Length == (Resource == "image" ? 0 : Queries.Count) &&
                Reports.All(Report => Fields.All(Field =>
                    Regex.Matches(Report, @"(?m)^[ \t]*" + Field + " = " +
                        End).Count == 1)) &&
                Sequence("External (buffer|fence|semaphore) handle=|" +
                    "Image format2 handle=[1-9]", Queries),
                "Missing external queries or unexpected handle support.");
        }
    }
}
