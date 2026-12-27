// SPDX-License-Identifier: MIT

using Microsoft.Build.Framework;
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using static Yukari.Tests.Files;

namespace Yukari.Tests
{
    // Read the two ICD enumeration tables, not every extension token in the
    // source, the loader's additions or the build machine's Vulkan device.
    internal sealed class VulkanScope
    {
        internal const int SM40 = 1;
        internal const int SM41 = 2;
        internal const int SM50 = 4;
        // One universal queue, the baseline limits and formats, and no
        // optional feature bits beyond the selected compression family.
        // Track this floor through the same sibling closure, not a new run.
        internal const int Minimum12 = 8;
        private const int Modes = SM40 | SM41 | SM50;
        private const int All = Modes | Minimum12;
        private readonly Dictionary<string, int> Capabilities =
            new Dictionary<string, int>(StringComparer.Ordinal);
        private readonly Dictionary<string, string> Extensions =
            new Dictionary<string, string>(StringComparer.Ordinal);
        private readonly HashSet<string> CoreFeatures = new HashSet<string>(
            StringComparer.Ordinal);
        private readonly HashSet<string> KnownExtensions = new HashSet<string>(
            StringComparer.Ordinal);
        private readonly Dictionary<string, (int Standard, int Wide)> Limits =
            new Dictionary<string, (int, int)>(StringComparer.Ordinal);
        private readonly Dictionary<string, int> CoreFormats =
            new Dictionary<string, int>(StringComparer.Ordinal);
        private readonly Dictionary<string, ImageQuery> ImageQueries =
            new Dictionary<string, ImageQuery>(StringComparer.Ordinal);
        private readonly Dictionary<string, int> PromotedFormats =
            new Dictionary<string, int>(StringComparer.Ordinal);
        private readonly Dictionary<string, string> Parameters =
            new Dictionary<string, string>(StringComparer.Ordinal);

        // Return the actual dependencies to MSBuild for the end-of-run check.
        internal readonly List<string> SourceFiles = new List<string>();

        private string Read(string Directory, string Name)
        {
            var PathName = Path.GetFullPath(Path.Combine(Directory, Name));
            SourceFiles.Add(PathName);
            var Text = File.ReadAllText(PathName);
            return Regex.Replace(Text, @"//[^\r\n]*|/\*[\s\S]*?\*/", " ");
        }

        // Only recognize the declaration forms used by these ICDs. Do not
        // silently drop a feature when the source changes shape.
        private static Match Declaration(string Source, string Pattern)
        {
            var Matches = Regex.Matches(Source, Pattern);
            Check(Matches.Count == 1, "Review the ICD declaration: " + Pattern);
            return Matches[0];
        }

        private void ReadTable(string Source, string Table, string Kind,
            Dictionary<string, string> Names)
        {
            string Body = Declaration(Source,
                @"\bconstexpr\s+VkExtensionProperties\s+" + Table +
                @"\s*\[\s*\]\s*=\s*\{([\s\S]*?)\}\s*;").Groups[1].Value.Trim();
            var Entry = new Regex(@"\G\s*\{\s*(VK_[A-Z0-9_]+)_EXTENSION_NAME" +
                @"\s*,\s*\1_SPEC_VERSION\s*\}\s*(?:,|$)");
            int Position = 0;
            while (Position < Body.Length)
            {
                var Item = Entry.Match(Body, Position);
                Check(Item.Success, "Unrecognized extension entry in " + Table);
                var Token = Item.Groups[1].Value;
                Check(Names.ContainsKey(Token),
                    "Unknown Vulkan token: " + Token);
                Extensions.Add(Names[Token], Kind);
                Position += Item.Length;
            }
            Check(Position > 0, "Empty extension table: " + Table);
            Declaration(Source, @"\bCount\s*=\s*ARRAYSIZE\((?:::)?" + Table +
                @"\)\s*;");
            Capabilities.Add(Kind + "Extensions", Modes);
        }

        private void ReadExtensions(string Directory, string Source,
            ITaskItem[] Definitions)
        {
            var Names = new Dictionary<string, string>(StringComparer.Ordinal);
            var Headers = Path.Combine(Directory, "Vulkan-Headers", "include",
                "vulkan");
            foreach (var File in new[] { "vulkan_core.h", "vulkan_win32.h" })
            {
                var Text = Read(Headers, File);
                if (File == "vulkan_core.h")
                {
                    var Enumeration = Declaration(Text,
                        @"enum VkFormat\s*\{([^}]+)\}");
                    foreach (Match Format in Regex.Matches(
                        Enumeration.Groups[1].Value,
                        @"\bVK_FORMAT_(\w+)\s*=\s*(\d{1,3}|10001560\d\d),"))
                    {
                        int Value = int.Parse(Format.Groups[2].Value);
                        var Table = Value < 1000156000 ?
                            CoreFormats : PromotedFormats;
                        Table.Add(
                            Format.Groups[1].Value.ToLowerInvariant(),
                            Value);
                    }
                    Check(CoreFormats.Values.OrderBy(Value => Value)
                        .SequenceEqual(Enumerable.Range(0, 185)),
                        "Unexpected Vulkan 1.0 format enumeration.");
                    Check(PromotedFormats.Values.OrderBy(Value => Value)
                        .SequenceEqual(Enumerable.Range(1000156000, 34)),
                        "Review Vulkan 1.1 format enumerants.");
                    Parameters.Add("PromotedFormat", "(?:" +
                        string.Join("|", PromotedFormats.Keys) + ")");
                    // A disabled core feature is not an unknown prerequisite.
                    var Body = Declaration(Text, @"struct\s+" +
                        @"VkPhysicalDeviceFeatures\s*\{([^}]+)\}");
                    foreach (Match Field in Regex.Matches(Body.Groups[1].Value,
                        @"\bVkBool32\s+(\w+);"))
                    {
                        CoreFeatures.Add(Field.Groups[1].Value);
                    }
                    Check(CoreFeatures.Count == 55,
                        "Unexpected VkPhysicalDeviceFeatures fields.");
                }
                foreach (Match Item in Regex.Matches(Text,
                    "(?m)^#define[ \\t]+(VK_[A-Z0-9_]+)_EXTENSION_NAME" +
                    "[ \\t]+\"(VK_\\w+)\""))
                {
                    Names.Add(Item.Groups[1].Value, Item.Groups[2].Value);
                }
            }
            ReadTable(Source, "g_Extensions", "Instance", Names);
            ReadTable(Source, "Extensions", "Device", Names);
            var Features = Read(Directory, "Properties2.cpp");
            Declaration(Features,
                @"maxMultiviewViewCount\s*=\s*Yukari::MaxViews;");
            var Rules = Definitions.ToDictionary(Item => Item.ItemSpec,
                StringComparer.Ordinal);
            KnownExtensions.UnionWith(Rules.Keys);
            foreach (var Pair in Extensions)
            {
                Check(Rules.TryGetValue(Pair.Key, out var Definition) &&
                    Definition.GetMetadata("Kind") == Pair.Value,
                    $"No CTS scope for {Pair.Value} extension {Pair.Key}");
            }
            foreach (var Definition in Definitions)
            {
                var Name = Definition.ItemSpec;
                var Version = Definition.GetMetadata("Promoted");
                Check(Version == "" || Version == "1.1" || Version == "1.2",
                    "Review the core version for " + Name);
                if (Version == "" && !Extensions.ContainsKey(Name))
                {
                    continue;
                }
                var Feature = Definition.GetMetadata("Feature");
                if (Feature.Length != 0)
                {
                    Declaration(Features, @"\b" + Regex.Escape(Feature) +
                        @"\s*=\s*VK_TRUE\s*;");
                }
                // These two promoted features are optional in core 1.2.
                // Both ICDs support them, but neither defines the minimum.
                bool Required = Version != "" &&
                    Feature != "drawIndirectCount" &&
                    Feature != "samplerMirrorClampToEdge";
                Capabilities.Add(Name, Required ? All : Modes);
            }
            foreach (var Name in KnownExtensions)
            {
                var Dependency = Rules[Name].GetMetadata("Depends");
                if (Dependency != "" && Capabilities.TryGetValue(Name,
                    out int Mask))
                {
                    Check(
                        Capabilities.TryGetValue(Dependency, out int Bits) &&
                            (Mask & Bits) == Mask,
                        Name + " requires " + Dependency);
                }
            }
        }

        private void ReadFeatures(string Source)
        {
            var Body = Declaration(Source, @"\bvkGetPhysicalDeviceFeatures\s*" +
                @"\([^)]*\)\s*\{([\s\S]*?)\r?\n\}").Groups[1].Value;
            var Block = Declaration(Body, @"if\s*\(physicalDevice->Options" +
                @"\.ShaderModel\(\)\s*>=\s*41\)\s*\{([^{}]+)\}");
            const string Feature = @"pFeatures->(\w+)\s*=\s*VK_TRUE\s*;";
            foreach (Match Item in Regex.Matches(Body, Feature))
            {
                bool Wide = Item.Index >= Block.Index &&
                    Item.Index < Block.Index + Block.Length;
                string Name = Item.Groups[1].Value;
                Check(CoreFeatures.Contains(Name),
                    "Unknown core feature: " + Name);
                bool Required = Name == "robustBufferAccess" ||
                    Name == "textureCompressionETC2";
                Capabilities.Add(Name, Wide ? SM41 | SM50 :
                    Required ? All : Modes);
            }
            var Rest = Regex.Replace(Body.Remove(Block.Index, Block.Length),
                Feature, "");
            Rest = Regex.Replace(Rest, @"Yukari::Trace\(""[^""]*""\);", "");
            var WideRest = Regex.Replace(Block.Groups[1].Value, Feature, "");
            Check(Regex.IsMatch(Rest, @"^\s*\*pFeatures\s*=\s*\{\s*\};\s*$") &&
                WideRest.Trim() == "" &&
                Capabilities.TryGetValue("robustBufferAccess", out int Robust)
                && Robust == All && Capabilities.TryGetValue(
                    "textureCompressionETC2", out int Etc) && Etc == All,
                "Review the ICD core feature declarations.");
        }

        internal VulkanScope(string Directory, ITaskItem[] Definitions)
        {
            var Source = Read(Directory, "Instance.cpp");
            var Header = Read(Directory, "YukariCore.h");
            ReadExtensions(Directory, Source, Definitions);
            ReadFeatures(Source);
            ReadLimits(Source, Header);
            ReadFormats(Directory, Source);
            ReadGroups(Directory, Source, Header);
            ReadSurface(Directory);
        }

        private void ReadLimits(string Source, string Header)
        {
            int Constant(string Name) => int.Parse(Declaration(Header,
                @"\bconstexpr\s+uint32_t\s+" + Name + @"\s*=\s*(\d+)\s*;")
                .Groups[1].Value);
            Declaration(Source, @"\*pQueueFamilyPropertyCount\s*=\s*1\s*;");
            Declaration(Source, @"Family\.queueFlags\s*=\s*" +
                @"VK_QUEUE_TRANSFER_BIT\s*\|\s*VK_QUEUE_GRAPHICS_BIT;");
            Declaration(Source,
                @"Family\.queueFlags\s*\|=\s*VK_QUEUE_COMPUTE_BIT;");
            Declaration(Source, @"Family\.queueCount\s*=\s*Yukari::MaxQueues;");
            Capabilities.Add("TwoQueues",
                Constant("MaxQueues") >= 2 ? Modes : 0);
            Declaration(Source, @"memoryTypes\[Yukari::LazyMemory\]" +
                @"\.propertyFlags\s*=\s*VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT" +
                @"\s*\|\s*VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;");
            Declaration(Source, @"Supported\s*\|=\s*" +
                @"VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;");
            Check(Constant("LazyMemory") < Constant("MemoryTypeCount"),
                "Unpublished transient attachment memory type.");
            Capabilities.Add("LazyAttachments", All);
            Declaration(Source,
                @"Limits\.maxColorAttachments\s*=\s*Yukari::ColorSlots;");
            int Colors = Constant("ColorSlots");
            Limits.Add("ColorAttachments", (Colors, Colors));
            var Outputs = Declaration(Source,
                @"Limits\.maxVertexOutputComponents\s*=\s*Options\." +
                @"ShaderModel\(\)\s*>=\s*41\s*\?\s*(\d+)\s*:\s*(\d+)\s*;");
            Declaration(Source, @"Limits\.maxFragmentInputComponents\s*=\s*" +
                @"Limits\.maxVertexOutputComponents;");
            // vktShaderRenderLimitTests also writes gl_Position.
            Limits.Add("VertexOutputs", (int.Parse(Outputs.Groups[2].Value) - 4,
                int.Parse(Outputs.Groups[1].Value) - 4));
            var Resources = Declaration(Source,
                @"Limits\.maxPerStageResources\s*=\s*(\d+)\s*;");
            foreach (var Type in new[] { "StorageBuffers", "StorageImages" })
            {
                var Field = Declaration(Source,
                    @"Limits\.maxPerStageDescriptor" + Type +
                    @"\s*=\s*Yukari::(\w+)\s*;").Groups[1].Value;
                int Count = Math.Min(int.Parse(Resources.Groups[1].Value) - 1,
                    Constant(Field));
                Limits.Add(Type, (Count, Count));
            }
            // vktSSBOLayoutTests, relaxed layouts at the default seed:
            // up to eight block instances plus the result buffer.
            var Buffers = Limits["StorageBuffers"];
            Check(Math.Min(Buffers.Standard, Buffers.Wide) >= 9,
                "Review relaxed storage block instance counts.");
            foreach (var Key in Limits.Keys)
            {
                Capabilities.Add(Key, All);
            }
            var Bias = Declaration(Source,
                @"Limits\.maxSamplerLodBias\s*=\s*(\d+)(?:\.\d+)?f;");
            Check(int.Parse(Bias.Groups[1].Value) >= 5,
                "Review the sampler LOD bias parameters.");
            Capabilities.Add("SamplerLodBias", All);
        }

        // The CTS gates these entry points on promoted device group
        // functionality, not on device_group_creation alone.
        private void ReadGroups(string Directory, string Source, string Header)
        {
            Declaration(Source, @"Group\.physicalDeviceCount\s*=\s*1;");
            Declaration(Source,
                @"pProperties->apiVersion\s*=\s*Yukari::ApiVersion;");
            var Api = Declaration(Header, @"\bApiVersion\s*=\s*" +
                @"VK_API_VERSION_1_(\d+)\s*;");
            int Minor = int.Parse(Api.Groups[1].Value);
            Check(Minor == 2, "Review the Vulkan 1.2 core coverage.");
            Capabilities.Add("Spirv13", All);
            Capabilities.Add("GroupEnumeration", All);
            var Dispatch = Read(Directory, "Dispatch.cpp");
            foreach (var Command in new[] { "TrimCommandPool",
                "GetDescriptorSetLayoutSupport", "BindBufferMemory2",
                "BindImageMemory2", "GetBufferMemoryRequirements2",
                "GetImageMemoryRequirements2", "CreateDescriptorUpdateTemplate",
                "DestroyDescriptorUpdateTemplate",
                "UpdateDescriptorSetWithTemplate",
                "GetPhysicalDeviceExternalBufferProperties",
                "GetPhysicalDeviceExternalFenceProperties",
                "GetPhysicalDeviceExternalSemaphoreProperties" })
            {
                Declaration(Dispatch, @"YukariEntry\(vk" + Command + @"\)");
            }
            foreach (var Query in new[] { "Features", "Properties" })
            {
                Declaration(Dispatch,
                    @"YukariEntry\(vkGetPhysicalDevice" + Query + @"2\)");
            }
            foreach (var Query in new[] { "Memory", "QueueFamily", "Format",
                "ImageFormat", "SparseImageFormat" })
            {
                Declaration(Dispatch, @"YukariPromoted\(vkGetPhysicalDevice" +
                    Query + @"Properties2\)");
            }
            Capabilities.Add("Core11", All);
            var Properties = Read(Directory, "Properties2.cpp");
            // Core availability is independent of the extension strings
            // removed by the CTS when creating a Vulkan 1.2 device.
            Declaration(Properties, @"Core11\.multiview\s*=\s*VK_TRUE;");
            foreach (var Feature in new[] { "samplerMirrorClampToEdge",
                "drawIndirectCount", "imagelessFramebuffer",
                "uniformBufferStandardLayout", "shaderSubgroupExtendedTypes",
                "separateDepthStencilLayouts", "hostQueryReset",
                "timelineSemaphore", "subgroupBroadcastDynamicId" })
            {
                Declaration(Properties, @"Core12\." + Feature +
                    @"\s*=\s*VK_TRUE;");
            }
            foreach (var Command in new[] { "CreateRenderPass2",
                "CmdBeginRenderPass2", "CmdNextSubpass2", "CmdEndRenderPass2",
                "CmdDrawIndirectCount", "CmdDrawIndexedIndirectCount",
                "GetSemaphoreCounterValue", "WaitSemaphores", "SignalSemaphore",
                "GetBufferDeviceAddress", "GetBufferOpaqueCaptureAddress",
                "GetDeviceMemoryOpaqueCaptureAddress" })
            {
                Declaration(Dispatch, @"Yukari(Promoted|Entry)\(vk" + Command +
                    @"\)");
            }
            Declaration(Dispatch,
                "\"vkResetQueryPool\"[^}]*::vkResetQueryPoolEXT");
            Capabilities.Add("Core12", All);
            Declaration(Properties, @"Group\.supportedStages\s*=\s*" +
                @"VK_SHADER_STAGE_COMPUTE_BIT;");
            Declaration(Properties, @"Group\.subgroupSize\s*=\s*" +
                @"Yukari::SubgroupWidth;");
            Declaration(Header, @"\bSubgroupWidth\s*=\s*32;");
            Declaration(Properties, @"Group\.supportedOperations\s*=\s*" +
                @"VK_SUBGROUP_FEATURE_BASIC_BIT\s*\|\s*" +
                @"VK_SUBGROUP_FEATURE_ARITHMETIC_BIT;");
            Capabilities.Add("ComputeSubgroups", All);
            // The arithmetic reference uses these two mask operations, not
            // the complete, separately advertised BALLOT feature group.
            var Waves = Read(Directory, "Subgroups.h");
            Check(Waves.Contains("OpGroupNonUniformBallotBitExtract") &&
                Waves.Contains("case OpGroupNonUniformBallot:"),
                "Review the subgroup arithmetic reference operations.");
            Capabilities.Add("SubgroupArithmetic", Modes);
            Declaration(Read(Directory, "FragmentStore.h"),
                @"VkResult\s+LowerFragmentCounter\(");
            Capabilities.Add("FragmentCounter", Modes);
            var Views = Declaration(Header, @"\bMaxViews\s*=\s*(\d+);");
            Check(int.Parse(Views.Groups[1].Value) == 6,
                "Review the multiview masks and limits.");
            Declaration(Properties, @"maxTimelineSemaphoreValueDifference" +
                @"\s*=\s*UINT64_MAX;");
            if (Extensions.ContainsKey("VK_KHR_timeline_semaphore"))
            {
                foreach (var Name in new[] { "GetSemaphoreCounterValue",
                    "WaitSemaphores", "SignalSemaphore" })
                {
                    Declaration(Dispatch, @"YukariEntry\(vk" + Name + @"KHR\)");
                }
            }
            if (Extensions.ContainsKey("VK_KHR_draw_indirect_count"))
            {
                Declaration(Dispatch,
                    @"YukariEntry\(vkCmdDrawIndirectCountKHR\)");
                Declaration(Dispatch,
                    @"YukariEntry\(vkCmdDrawIndexedIndirectCountKHR\)");
            }
            if (Extensions.ContainsKey("VK_KHR_create_renderpass2"))
            {
                foreach (var Name in new[] { "CreateRenderPass2",
                    "CmdBeginRenderPass2", "CmdNextSubpass2",
                    "CmdEndRenderPass2" })
                {
                    Declaration(Dispatch, @"YukariEntry\(vk" + Name + @"KHR\)");
                }
            }
            Declaration(Dispatch, "\"vkEnumeratePhysicalDeviceGroups\"" +
                "[^}]*::vkEnumeratePhysicalDeviceGroupsKHR");
            if (Extensions.ContainsKey("VK_KHR_device_group_creation"))
            {
                Declaration(Dispatch,
                    @"YukariEntry\(vkEnumeratePhysicalDeviceGroupsKHR\)");
            }
            Declaration(Read(Directory, "Device.cpp"),
                @"VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO\)\s*" +
                @"\{[^{}]+Group->physicalDeviceCount\s*>\s*1\b");
            foreach (var Command in new[] { "CmdSetDeviceMask",
                "CmdDispatchBase", "GetDeviceGroupPeerMemoryFeatures" })
            {
                Declaration(Dispatch, @"YukariEntry\(vk" + Command + @"\)");
            }
            Capabilities.Add("SingleDeviceGroup", All);
            foreach (var Command in new[] { "AcquireNextImage2",
                "GetDeviceGroupPresentCapabilities",
                "GetDeviceGroupSurfacePresentModes",
                "GetPhysicalDevicePresentRectangles" })
            {
                Declaration(Dispatch, @"YukariEntry\(vk" + Command + @"KHR\)");
            }
            Capabilities.Add("GroupPresentation",
                Extensions.ContainsKey("VK_KHR_win32_surface") &&
                Extensions.ContainsKey("VK_KHR_swapchain") ? Modes : 0);
        }

        // The incremental-present reference factory does not require the
        // extension. Its registration depends on the surface capabilities.
        private void ReadSurface(string Directory)
        {
            var Surface = Read(Directory, "Surface.cpp");
            Declaration(Surface, @"\*pPresentModeCount\s*=\s*1;");
            Declaration(Surface, @"Caps\.supportedTransforms\s*=\s*" +
                @"Caps\.currentTransform;");
            void Parameter(string Name, string Pattern)
            {
                var Value = Declaration(Surface, Pattern);
                Parameters.Add(Name, Value.Groups[1].Value.ToLowerInvariant());
            }
            Parameter("PresentMode",
                @"\*pPresentModes\s*=\s*VK_PRESENT_MODE_(\w+)_KHR;");
            Parameter("Transform", @"Caps\.currentTransform\s*=\s*" +
                @"VK_SURFACE_TRANSFORM_(\w+)_BIT_KHR;");
            Parameter("Alpha", @"Caps\.supportedCompositeAlpha\s*=\s*" +
                @"VK_COMPOSITE_ALPHA_(\w+)_BIT_KHR;");
        }

        internal sealed class ImageQuery
        {
            internal int Format;
            internal int Tiling;
            internal int Usage;
            internal int[] Views;
        }

        // The compatibility factory visits all core formats in enum order,
        // including unsupported views before the first successful query.
        private static string ViewClass(string Name)
        {
            if (Name.EndsWith("_block", StringComparison.Ordinal))
            {
                return Regex.Replace(Name, @"_(unorm|snorm|srgb)_block$", "");
            }
            if (Name.StartsWith("d", StringComparison.Ordinal) ||
                Name == "s8_uint")
            {
                return Name;
            }
            int Bits = Regex.Matches(Name.Split('_')[0], @"\d+").Cast<Match>()
                .Sum(Component => int.Parse(Component.Value));
            return Bits + "bit";
        }

        private void ReadFormats(string Directory, string Source)
        {
            var Formats = Declaration(Source,
                @"\bvkGetPhysicalDeviceFormatProperties\s*\([^)]*\)\s*" +
                @"\{([\s\S]*?)\r?\n\}").Groups[1].Value;
            var Native = Declaration(Read(Directory, "Image.cpp"),
                @"\bYukari::NativeFormat\(VkFormat Format\)\s*" +
                @"\{([\s\S]*?)\r?\n\}").Groups[1].Value;
            var Graphics = Read(Directory, "Graphics.h");
            string Function(string Name) => Declaration(Graphics,
                @"\b" + Name + @"\(VkFormat Format\)\s*" +
                @"\{([\s\S]*?)\r?\n    \}").Groups[1].Value;
            string[] Tokens(string Text) => Regex.Matches(Text,
                @"\bVK_FORMAT_(\w+)").Cast<Match>().Select(Item =>
                    Item.Groups[1].Value.ToLowerInvariant()).ToArray();
            void Parameter(string Name, IEnumerable<string> Values)
            {
                var List = Values.Distinct().ToArray();
                Check(List.Length > 0, "No formats for " + Name);
                Parameters.Add(Name, "(?:" + string.Join("|", List) + ")");
            }
            // NativeFormat switches on Components, including the ABGR aliases.
            // The transfer factories use uncompressed color images. Do not
            // infer attachment or storage support from sampling support.
            Declaration(Native, @"switch\s*\(Components\(Format\)\)");
            var Mapped = Tokens(Native);
            var Etc = Mapped.Where(Name =>
                Regex.IsMatch(Name, @"^(etc2|eac)_\w+_block$"));
            Check(Etc.Distinct().Count() == 10,
                "Review the ETC2/EAC format mappings.");
            Parameter("Etc", Etc);
            var Colors = new HashSet<string>(Mapped.Where(Name =>
                !Name.EndsWith("_block", StringComparison.Ordinal)),
                StringComparer.Ordinal);
            Colors.ExceptWith(Tokens(Function("IsDepthFormat")));
            foreach (Match Alias in Regex.Matches(Function("Components"),
                @"case\s+VK_FORMAT_(\w+):\s*return\s+VK_FORMAT_(\w+);"))
            {
                if (Colors.Contains(Alias.Groups[2].Value.ToLowerInvariant()))
                {
                    Colors.Add(Alias.Groups[1].Value.ToLowerInvariant());
                }
            }
            var SampleOnly = Tokens(Function("SampleOnlyColor"));
            var Storage = Function("StorageImage");
            var Writable = Tokens(Storage).Concat(
                Tokens(Function("FloatStorage")));
            var Targets = Colors.Except(SampleOnly).ToArray();
            Parameter("Color", Colors);
            Parameter("SampleOnly", Colors.Intersect(SampleOnly));
            Parameter("Attachment", Targets);
            Parameter("Storage", Colors.Intersect(Writable));
            Parameter("Filterable", Targets.Where(Name =>
                !Regex.IsMatch(Name, @"_[us]int(_|$)")));
            Declaration(Formats,
                @"if\s*\(pFormatProperties->optimalTilingFeatures" +
                @"\)\s*\{\s*pFormatProperties->optimalTilingFeatures\s*\|=" +
                @"\s*VK_FORMAT_FEATURE_TRANSFER_SRC_BIT\s*\|\s*" +
                @"VK_FORMAT_FEATURE_TRANSFER_DST_BIT;");
            Capabilities.Add("OptimalCopies", All);
            Declaration(Formats, @"if\s*\(!Depth && !Float && !Integer && " +
                @"!Yukari::SampleOnlyColor\(format\)\)\s*\{[^{}]+" +
                @"VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;");
            var Additional = Targets.Where(Name =>
                Regex.IsMatch(Name, @"_snorm(_pack32)?$|_ufloat_pack32$") ||
                Name == "b4g4r4a4_unorm_pack16" ||
                Name == "r16g16b16a16_unorm");
            Parameter("WideUnorm", Targets.Where(Name =>
                Name == "r16g16b16a16_unorm"));
            Parameter("AdditionalTarget", Additional);
            Capabilities.Add("ColorTargets", All);
            Check(Formats.Contains("VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT") &&
                Formats.Contains("VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT")
                && Storage.Contains("case VK_FORMAT_A2B10G10R10_UNORM_PACK32:"),
                "Review packed storage image and texel buffer support.");
            Capabilities.Add("PackedStorage", All);
            foreach (var Kind in new[] { "IMAGE", "TEXEL_BUFFER" })
            {
                Declaration(Formats, @"if\s*\(format == VK_FORMAT_R32_UINT" +
                    @"\s*\|\|\s*format == VK_FORMAT_R32_SINT\)\s*\{[^{}]+" +
                    "VK_FORMAT_FEATURE_STORAGE_" + Kind + "_ATOMIC_BIT;");
            }
            Capabilities.Add("StorageAtomics", All);
            Check(Native.Contains("case VK_FORMAT_D32_SFLOAT_S8_UINT:") &&
                Formats.Contains("VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT"),
                "Review depth/stencil sampling support.");
            Capabilities.Add("SampledDepthStencil", All);
            Declaration(Formats,
                @"VK_FORMAT_FEATURE_BLIT_SRC_BIT\s*\|\s*" +
                @"VK_FORMAT_FEATURE_BLIT_DST_BIT\s*\|");
            Declaration(Formats,
                @"if\s*\(format == VK_FORMAT_D32_SFLOAT_S8_UINT" +
                @"\)\s*\{\s*return;\s*\}");
            Capabilities.Add("DepthBlit", All);
            Capabilities.Add("DepthStencilBlit", All);
            // Native filtering is probed at device creation. Keep every
            // applicable case in the offline plan even on a limited adapter.
            Declaration(Formats, @"if\s*\(!Integer\s*&&\s*\(format\s*!=\s*" +
                @"VK_FORMAT_R32G32_SFLOAT\s*\|\|\s*" +
                @"physicalDevice->Samples\.LinearRG\)\)\s*\{[^{}]*" +
                @"VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;");
            Capabilities.Add("LinearFiltering", All);
            // Linear copies require both transfer bits. BGRA may use a
            // swizzle, but the host layout is independent of the adapter.
            var Linear = Regex.Matches(Formats,
                @"if\s*\(([^{}]+)\)\s*\{\s*pFormatProperties->" +
                @"linearTilingFeatures\s*\|=[^;]*" +
                @"VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;");
            var Sources = Linear.Cast<Match>().SelectMany(Item =>
                Tokens(Item.Groups[1].Value));
            Declaration(Formats, @"if\s*\(!Integer\)\s*\{\s*pFormatProperties->" +
                @"linearTilingFeatures\s*\|=\s*" +
                @"VK_FORMAT_FEATURE_TRANSFER_DST_BIT;");
            var LinearColors = Sources.Intersect(Colors).ToArray();
            Check(new[] { "r8g8b8a8_uint", "r16g16b16a16_uint",
                "r32g32b32a32_uint" }.All(LinearColors.Contains),
                "Review dedicated linear image allocation sizes.");
            Parameter("Linear", LinearColors);
            Declaration(Source,
                @"maxMipLevels\s*=\s*Mipmapped\s*\?\s*13\s*:\s*1;");
            Declaration(Source, @"maxArrayLayers\s*=\s*tiling == " +
                @"VK_IMAGE_TILING_LINEAR\s*\?\s*1\s*:\s*Yukari::MaxLayers;");
            Declaration(Source, @"if\s*\(Mipmapped && !flags && " +
                @"!\(usage & VK_IMAGE_USAGE_STORAGE_BIT\)\s*&&\s*" +
                @"!Yukari::SampleOnlyColor\(format\)\s*&&\s*" +
                @"physicalDevice->Samples\.Four\[format\]\)");
            Capabilities.Add("LinearCopies", All);

            // A nonempty tiling is required on the base image. The usage
            // itself need only be supported by a compatible view format.
            var Depth = Mapped.Intersect(Tokens(Function("IsDepthFormat")));
            var Optimal = Colors.Concat(Depth).Concat(Etc).ToArray();
            var Destinations = Targets.Where(Name =>
                !Regex.IsMatch(Name, @"_[us]int(_|$)"))
                .Except(Tokens(Function("Packed16"))).Union(LinearColors)
                .Concat(Depth.Where(Name => Name != "d32_sfloat_s8_uint"))
                .ToArray();
            var Sampled = Linear.Cast<Match>().Where(Item =>
                Item.Value.Contains("VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT"))
                .SelectMany(Item => Tokens(Item.Groups[1].Value));
            var Classes = CoreFormats.Where(Item => Item.Value != 0)
                .OrderBy(Item => Item.Value).Select(Item => Item.Key)
                .GroupBy(ViewClass).ToArray();
            void AddUsage(
                string Name,
                int Usage,
                IEnumerable<string> Views,
                bool IsLinear = false)
            {
                var Images = IsLinear ? Destinations : Optimal;
                var Supported = new HashSet<string>(Views);
                string Suffix = (IsLinear ? "_linear_" : "_optimal_") +
                    Name + "_bit";
                foreach (var Group in Classes)
                {
                    var First = Group.FirstOrDefault(Supported.Contains);
                    if (First == null)
                    {
                        continue;
                    }
                    var Queries = Group.TakeWhile(View => View != First)
                        .Append(First).Select(View => CoreFormats[View])
                        .ToArray();
                    foreach (var Image in Group.Intersect(Images))
                    {
                        ImageQueries.Add(Image + Suffix, new ImageQuery
                        {
                            Format = CoreFormats[Image],
                            Tiling = IsLinear ? 1 : 0,
                            Usage = Usage,
                            Views = Queries
                        });
                    }
                }
            }
            AddUsage("transfer_src", 1, Optimal);
            AddUsage("transfer_dst", 2, Optimal);
            AddUsage("sampled", 4, Optimal);
            AddUsage("storage", 8, Colors.Intersect(Writable));
            AddUsage("color_attachment", 16, Targets);
            AddUsage("depth_stencil_attachment", 32, Depth);
            AddUsage("input_attachment", 128, Targets.Concat(Depth));
            AddUsage("transfer_src", 1, LinearColors, true);
            AddUsage("transfer_dst", 2, Destinations, true);
            AddUsage("sampled", 4, Sampled, true);
            Parameter("ExtendedUsage", ImageQueries.Keys);
        }

        internal string Description => string.Join(", ", Extensions.Keys
            .OrderBy(Name => Name, StringComparer.Ordinal));

        // The CTS info cases must observe the capabilities that generated
        // this plan. Additional loader extensions never enable a rule.
        internal sealed class Profile
        {
            internal readonly string[] Cases;
            internal readonly string[] InstanceExtensions;
            internal readonly string[] DeviceExtensions;
            internal readonly Dictionary<string, bool> Features;
            internal readonly IReadOnlyDictionary<string, int> CoreFormats;
            internal readonly IReadOnlyDictionary<string, ImageQuery>
                ImageQueries;
            internal readonly IReadOnlyDictionary<string, int> PromotedFormats;

            internal Profile(VulkanScope Scope, int Mask, string[] Cases)
            {
                this.Cases = Cases;
                CoreFormats = Scope.CoreFormats;
                ImageQueries = Scope.ImageQueries;
                PromotedFormats = Scope.PromotedFormats;
                string[] Names(string Kind) => Scope.Extensions
                    .Where(Item => Item.Value == Kind)
                    .Select(Item => Item.Key).ToArray();
                InstanceExtensions = Names("Instance");
                DeviceExtensions = Names("Device");
                Features = Scope.CoreFeatures.ToDictionary(Name => Name,
                    Name => Scope.Capabilities.TryGetValue(Name, out int Bits)
                        && (Bits & Mask) != 0, StringComparer.Ordinal);
            }
        }

        internal Group[] Groups(ITaskItem[] Items)
        {
            var Covered = new HashSet<string>(StringComparer.Ordinal);
            var Result = new List<Group>();
            foreach (var Item in Items)
            {
                var Needs = Item.GetMetadata("Requires").Split(',')
                    .Select(Key => Key.Trim()).ToArray();
                int Mask = Item.GetMetadata("RegressionOnly") == "true" ?
                    Modes : All;
                foreach (var Key in Needs)
                {
                    if (!Capabilities.TryGetValue(Key, out var Available))
                    {
                        Check(KnownExtensions.Contains(Key) ||
                            CoreFeatures.Contains(Key),
                            "Unknown CTS prerequisite: " + Key);
                    }
                    Mask &= Available;
                }
                // A quantity can qualify an optional feature. Its rule is
                // still defined when that feature is disabled (e.g. color
                // attachment counts without independent blend).
                var Limit = Item.GetMetadata("Limit");
                if (Limit != "")
                {
                    Check(Limits.ContainsKey(Limit) && Needs.Contains(Limit),
                        "Unknown CTS limit: " + Limit);
                    Covered.Add(Limit);
                }
                if (Mask != 0)
                {
                    Covered.UnionWith(Needs);
                    var Pattern = Regex.Replace(Item.GetMetadata("Pattern"),
                        @"\{([A-Za-z]\w*)\}", Part =>
                            Parameters[Part.Groups[1].Value]);
                    Result.Add(new Group(Item, Pattern, Mask, Limit));
                }
            }
            Covered.Add("robustBufferAccess");
            Covered.Add("textureCompressionETC2");
            foreach (var Pair in Capabilities)
            {
                Check(Pair.Value == 0 || Covered.Contains(Pair.Key),
                    "Missing CTS rules for " + Pair.Key);
            }
            return Result.ToArray();
        }

        internal sealed class Group
        {
            internal readonly string List;
            internal readonly string Prefix;
            internal readonly int Mask;
            internal readonly string Limit;
            private readonly Regex Pattern;
            private readonly string Reference;
            private readonly string Replace;
            private readonly string With;
            private readonly int Expected;
            internal int Count;

            internal Group(ITaskItem Item, string Expression, int Mask,
                string Limit)
            {
                this.Mask = Mask;
                this.Limit = Limit;
                List = "vk-default/" + Item.GetMetadata("List") + ".txt";
                Prefix = "dEQP-VK." + Item.ItemSpec + ".";
                Check(Expression != "", "Missing CTS pattern: " + Prefix);
                Pattern = new Regex(@"\G(?:" + Expression + @")\z",
                    RegexOptions.CultureInvariant |
                    RegexOptions.IgnorePatternWhitespace);
                Reference = Regex.Replace(Item.GetMetadata("Like"), @"\s", "");
                Replace = Item.GetMetadata("Replace");
                With = Item.GetMetadata("With");
                Check((Replace == "") == (With == "") &&
                    (Replace == "" || Reference == "") &&
                    (Limit == "" || (Replace == "" && Reference == "" &&
                        Pattern.GetGroupNumbers().Length == 2)),
                    "Conflicting CTS prerequisites: " + Prefix);
                var Number = Item.GetMetadata("Count");
                Expected = Number.Length == 0 ? 0 : int.Parse(Number);
                Check(Number.Length == 0 || Expected > 0,
                    "Invalid registration count: " + Prefix);
            }

            internal bool Match(string Name, out string Related, out int Needed)
            {
                Related = null;
                Needed = 0;
                if (!Name.StartsWith(Prefix, StringComparison.Ordinal))
                {
                    return false;
                }
                var Match = Pattern.Match(Name, Prefix.Length);
                if (!Match.Success)
                {
                    return false;
                }
                if (Limit.Length != 0)
                {
                    Needed = int.Parse(Match.Groups[1].Value);
                }
                else if (Reference.Length != 0)
                {
                    Related = "dEQP-VK." + Match.Result(Reference);
                }
                else if (Replace.Length != 0)
                {
                    Related = Name.Replace(Replace, With);
                }
                Check(Related != Name, "Self-referencing CTS rule: " + Name);
                return true;
            }

            internal void Verify()
            {
                Check(Count > 0 && (Expected == 0 || Count == Expected),
                    "Unexpected CTS coverage for " + Prefix + Pattern + ": " +
                        Count);
            }
        }

        // Resolve sibling dependencies within each Khronos sublist. A mask
        // can only gain bits. Unrooted cycles cannot introduce a test, and
        // an advanced-only sibling cannot enable a test on the baseline.
        internal IEnumerable<KeyValuePair<string, int>> Select(string[] Rows,
            Group[] Rules, HashSet<string> Floor)
        {
            var Selected = new Dictionary<string, int>(StringComparer.Ordinal);
            var Pending = new List<(string Name, Group Rule, string Related)>();
            foreach (var Name in Rows)
            {
                foreach (var Rule in Rules)
                {
                    if (!Rule.Match(Name, out var Related, out int Needed))
                    {
                        continue;
                    }
                    if (Related != null)
                    {
                        Pending.Add((Name, Rule, Related));
                        continue;
                    }
                    int Mask = Rule.Mask;
                    if (Rule.Limit != "")
                    {
                        var Maximum = Limits[Rule.Limit];
                        Mask &= (Needed <= Maximum.Standard ?
                            SM40 | Minimum12 : 0) |
                            (Needed <= Maximum.Wide ? SM41 | SM50 : 0);
                    }
                    if (Mask != 0)
                    {
                        ++Rule.Count;
                        Selected.TryGetValue(Name, out int Previous);
                        Selected[Name] = Previous | Mask;
                    }
                }
            }
            bool Changed;
            do
            {
                Changed = false;
                foreach (var Item in Pending)
                {
                    Selected.TryGetValue(Item.Related, out int Available);
                    int Mask = Item.Rule.Mask & (Floor.Contains(Item.Related) ?
                        All : Available);
                    Selected.TryGetValue(Item.Name, out int Previous);
                    if ((Mask & ~Previous) != 0)
                    {
                        Selected[Item.Name] = Previous | Mask;
                        Changed = true;
                    }
                }
            } while (Changed);
            foreach (var Item in Pending)
            {
                if (Floor.Contains(Item.Related) ||
                    (Selected.TryGetValue(Item.Related, out int Mask) &&
                        (Mask & Item.Rule.Mask) != 0))
                {
                    ++Item.Rule.Count;
                }
            }
            foreach (var Name in Rows)
            {
                if (Selected.TryGetValue(Name, out int Mask) &&
                    !Floor.Contains(Name))
                {
                    yield return new KeyValuePair<string, int>(Name, Mask);
                }
            }
        }
    }
}
