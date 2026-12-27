// SPDX-License-Identifier: MIT

using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.RegularExpressions;
using System.Xml;
using static Yukari.Tests.Files;

namespace Yukari.Tests
{
    internal sealed partial class Evidence
    {
        private string Table(string Kind) => Node.SelectNodes("Text")
            .Cast<XmlNode>().Select(Item => Item.InnerText)
            .Single(Text => Text.StartsWith(Kind + " = {",
                StringComparison.Ordinal));

        private void CheckLimits()
        {
            var Fields = Regex.Matches(Table("VkPhysicalDeviceLimits"),
                @"(?m)^\s*(\w+) =\s*(\{[^{}]+\}|[^\r\n{}]+)\r?$").Cast<Match>()
                .ToDictionary(Item => Item.Groups[1].Value,
                    Item => Item.Groups[2].Value.Trim());
            Check(Fields.Count == 106, "Incomplete VkPhysicalDeviceLimits.");
            var Checked = new HashSet<string>();
            double[] Numbers(string Key, int Width = 1)
            {
                Checked.Add(Key);
                var Value = Fields[Key];
                var Parts = Value.Trim('{', '}', ' ').Split(',');
                bool Float = Regex.IsMatch(Key,
                    "^(maxSampler(LodBias|Anisotropy)|(min|max)InterpolationOffset|" +
                    "(pointSize|lineWidth)(Range|Granularity)|viewportBoundsRange|" +
                    "timestampPeriod)$");
                Check((Width > 1) == Regex.IsMatch(Value, @"^\{[^{}]+\}$") &&
                    Parts.Length == Width && Parts.All(Part => Regex.IsMatch(
                        Part.Trim(), Float ? @"^-?\d+(\.\d+)?$" : @"^-?\d+$")),
                    "Invalid limit: " + Key);
                return Parts.Select(Part => double.Parse(Part,
                    CultureInfo.InvariantCulture)).ToArray();
            }
            double Scalar(string Key) => Numbers(Key)[0];
            foreach (var Limit in Test.Limits)
            {
                string Key = Limit.ItemSpec;
                string Samples = Limit.GetMetadata("Samples");
                if (Samples.Length != 0)
                {
                    Checked.Add(Key);
                    var Flags = Fields[Key].Split('|');
                    Check(Flags.Contains("VK_SAMPLE_COUNT_1_BIT") &&
                        Flags.All(Flag => Regex.IsMatch(Flag,
                            "^VK_SAMPLE_COUNT_(1|4)_BIT$")) &&
                        Flags.Distinct().Count() == Flags.Length &&
                        (Samples == "Optional" || Flags.Length ==
                            (Samples == "4" ? 2 : 1)), "Invalid samples: " +
                                Key);
                    continue;
                }
                string Range = Limit.GetMetadata("Alignment");
                if (Range.Length != 0)
                {
                    var Bounds = Range.Split(',').Select(long.Parse).ToArray();
                    long N = checked((long)Scalar(Key));
                    Check(N >= Bounds[0] && N <= Bounds[1] &&
                        (N & (N - 1)) == 0,
                        "Invalid alignment: " + Key);
                    continue;
                }
                string Rule = Limit.GetMetadata("Exact");
                bool Exact = Rule.Length != 0;
                if (!Exact)
                {
                    Rule = Limit.GetMetadata("Minimum");
                }
                var Expected = Rule.Split(',').Select(int.Parse).ToArray();
                var Values = Numbers(Key, Expected.Length);
                for (int I = 0; I < Values.Length; ++I)
                {
                    Check(Exact ? Values[I] == Expected[I] :
                        Values[I] >= Expected[I],
                        "Unexpected limit: " + Key + " component " + I);
                }
            }
            var Total = Scalar("maxColorAttachments");
            foreach (string Kind in new[] { "UniformBuffers", "StorageBuffers",
                "SampledImages", "StorageImages", "InputAttachments" })
            {
                Total += Scalar("maxPerStageDescriptor" + Kind);
            }
            Check(Scalar("maxPerStageResources") >= Math.Min(128, Total),
                "Insufficient per-stage resources.");
            var Size = Numbers("maxViewportDimensions", 2);
            var View = Numbers("viewportBoundsRange", 2);
            double Span = 2 * Size.Max();
            Check(Size[0] >= Scalar("maxFramebufferWidth") &&
                Size[1] >= Scalar("maxFramebufferHeight") &&
                View[0] <= -Span && View[1] >= Span - 1 &&
                Scalar("minTexelOffset") <= -8 && Checked.Count == 106,
                "Insufficient viewport or texel range, or unchecked limit.");
        }

        private void CheckFormat()
        {
            if (Leaf == "compressed_formats" || Leaf == "depth_stencil")
            {
                return;
            }
            var Properties = Table("VkFormatProperties");
            var Columns = new[] { "linearTiling", "optimalTiling", "buffer" }
                .ToDictionary(Column => Column, Column => Regex.Matches(
                    Properties,
                    @"(?m)^[ \t]*" + Column + @"Features = ([^\r\n]*)\r?$")
                    .Cast<Match>().Single().Groups[1].Value.Split('|'));
            if (Test.Profile.PromotedFormats.ContainsKey(Leaf))
            {
                Check(Columns.Values.All(Bits => Bits.Length == 1 &&
                    Bits[0].Length == 0), "Unexpected promoted format bits.");
            }
            foreach (var Tiling in new[] { "linearTiling", "optimalTiling" })
            {
                var Bits = Columns[Tiling];
                Check(!Bits.Contains("VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT") ||
                    (Bits.Contains("VK_FORMAT_FEATURE_TRANSFER_SRC_BIT") &&
                    Bits.Contains("VK_FORMAT_FEATURE_TRANSFER_DST_BIT")),
                    "Missing sampled image transfer bits: " + Tiling);
            }
            var Rule = Test.Formats.SingleOrDefault(Item => Regex.IsMatch(Leaf,
                "^(?:" + Item.GetMetadata("Pattern") + ")$"));
            if (Rule == null)
            {
                return;
            }
            const string Symbols = "SBLWACDMTVUXY";
            var Flags = new[] { "SAMPLED_IMAGE", "BLIT_SRC",
                "SAMPLED_IMAGE_FILTER_LINEAR", "STORAGE_IMAGE",
                "STORAGE_IMAGE_ATOMIC", "COLOR_ATTACHMENT", "BLIT_DST",
                "COLOR_ATTACHMENT_BLEND", "DEPTH_STENCIL_ATTACHMENT",
                "VERTEX_BUFFER", "UNIFORM_TEXEL_BUFFER", "STORAGE_TEXEL_BUFFER",
                "STORAGE_TEXEL_BUFFER_ATOMIC" };
            foreach (var Symbol in Rule.GetMetadata("Bits"))
            {
                string Bit = "VK_FORMAT_FEATURE_" +
                    Flags[Symbols.IndexOf(Symbol)] +
                    "_BIT";
                string Column = "VUXY".IndexOf(Symbol) >= 0 ? "buffer" :
                    "optimalTiling";
                Check(Columns[Column].Contains(Bit), "Missing " + Column + " " +
                    Bit);
            }
        }

        private void CheckSupportedFeature(
            string Structure,
            string Field,
            int Type)
        {
            var Info = Table(Structure);
            Check(Node["Result"].InnerText == "Querying succeeded" &&
                Count("Single feature query type=" + Type + End) == 2 &&
                Regex.IsMatch(Info, @"(?m)^\s*" + Field + " = 1" + End),
                "Missing repeated feature query: " + Field);
        }

        private void CheckProperties()
        {
            if (Name == "dEQP-VK.info.device_properties")
            {
                Check(Regex.IsMatch(Node.InnerText,
                    @"(?m)^\s*driverVersion = " + Test.Version + End),
                    "Driver version does not match the DLL.");
                CheckLimits();
            }
            if (Starts("api.info.format_properties."))
            {
                CheckFormat();
            }
            if (Starts("api.info.image_format_properties2.2d.") &&
                Test.Profile.PromotedFormats.TryGetValue(Leaf, out int Format))
            {
                CheckPromotedImage(Format);
            }
            if (Starts("image.extended_usage_bit_compatibility."))
            {
                CheckExtendedUsage();
            }
            if (Starts("api.info.get_physical_device_properties2.features."))
            {
                if (Leaf == "timeline_semaphore_features")
                {
                    CheckSupportedFeature(
                        "VkPhysicalDeviceTimelineSemaphoreFeatures",
                        "timelineSemaphore",
                        1000207000);
                }
                if (Leaf == "shader_subgroup_extended_types_features")
                {
                    CheckSupportedFeature(
                        "VkPhysicalDeviceShaderSubgroupExtendedTypesFeatures",
                        "shaderSubgroupExtendedTypes",
                        1000175000);
                }
            }
            if (Name == "dEQP-VK.api.info.vulkan1p2_limits_validation." +
                "timeline_semaphore")
            {
                var Info = Table("VkPhysicalDeviceTimelineSemaphoreProperties");
                Check(Node["Result"].InnerText == "pass" &&
                    Line("Timeline difference=" + ulong.MaxValue) &&
                    Regex.IsMatch(Info,
                        @"(?m)^\s*maxTimelineSemaphoreValueDifference = " +
                        ulong.MaxValue + End),
                    "Missing timeline semaphore value difference.");
            }
            if (Starts("api.external.") &&
                (Leaf == "info" || Leaf == "info_binary" ||
                    Leaf == "info_timeline"))
            {
                CheckExternalQueries();
            }
            if (Name == "dEQP-VK.info.instance_extensions" ||
                Name == "dEQP-VK.info.device_extensions")
            {
                var Expected = Leaf == "instance_extensions" ?
                    Test.Profile.InstanceExtensions :
                    Test.Profile.DeviceExtensions;
                var Observed = Regex.Matches(Node.InnerText,
                    @"(?m)^[ \t]*extensionName = (VK_\w+)\r?$").Cast<Match>()
                    .Select(Row => Row.Groups[1].Value).ToArray();
                foreach (var Extension in Expected)
                {
                    Check(Observed.Count(Item => Item == Extension) == 1,
                        "Missing or duplicate ICD extension: " + Extension);
                }
            }
            if (Name == "dEQP-VK.info.device_features")
            {
                var Observed = Regex.Matches(Table("VkPhysicalDeviceFeatures"),
                    @"(?m)^[ \t]*(\w+) = ([01])\r?$").Cast<Match>()
                    .ToDictionary(Row => Row.Groups[1].Value,
                        Row => Row.Groups[2].Value == "1");
                foreach (var Feature in Test.Profile.Features)
                {
                    Check(Observed.TryGetValue(Feature.Key, out bool Value) &&
                        Value == Feature.Value,
                        "Unexpected device feature: " + Feature.Key);
                }
            }
            if (Name == "dEQP-VK.info.physical_device_groups" ||
                Starts("device_group.") ||
                Starts("compute.pipeline.device_group.") ||
                Name == "dEQP-VK.wsi.win32.swapchain.render.device_group")
            {
                Check(Line("vkEnumeratePhysicalDeviceGroupsKHR " +
                    "groups=1 devices=1"),
                    "Missing single-device group enumeration.");
            }
            if (Name == "dEQP-VK.info.device_queue_family_properties")
            {
                Check(Regex.IsMatch(Node.InnerText,
                    @"(?m)^\s*queueFlags = VK_QUEUE_COMPUTE_BIT\|" +
                    @"VK_QUEUE_GRAPHICS_BIT\|VK_QUEUE_TRANSFER_BIT\s*queueCount = 2$") &&
                    Regex.Matches(Node.InnerText, "queueCount = ").Count == 1,
                    "Incorrect queue family properties.");
            }
        }
    }
}
