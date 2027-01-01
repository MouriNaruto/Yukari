// SPDX-License-Identifier: MIT

using System;
using System.Linq;
using System.Text.RegularExpressions;
using static Yukari.Tests.Files;

namespace Yukari.Tests
{
    internal sealed partial class Evidence
    {
        // Local scatters can finish together. Match slots in issue order
        // and require every individual result before the covering event.
        private void CheckPointStatistics()
        {
            if (!Text.Contains(" pending=") &&
                !Text.Contains("Point statistics"))
            {
                return;
            }
            var Invocations = new string[64];
            var Bounds = new int[64];
            int Pending = 0;
            int Read = 0;
            int Draws = 0;
            int Queued = 0;
            string Draw = @"DrawInstanced groups=\d+,\d+,\d+ " +
                @"expected=([1-9]\d*) ";
            string Queue = Draw + @"pending=(\d+) bound=([1-9]\d*) " +
                @"draws=[1-9]\d*" + End;
            string Result = @"Point statistics slot=(\d+) " +
                @"VSInvocations=(\d+) GSInvocations=(\d+) " +
                @"PSInvocations=(\d+) points=(\d+)" + End;
            foreach (Match Line in All("(DrawInstanced |Point statistics |" +
                Event + "|" + Submit + @")[^\r\n]*"))
            {
                string Step = Line.Groups[1].Value;
                if (Step == "DrawInstanced ")
                {
                    Check(Read == 0, "Draw inside counter retirement.");
                    ++Draws;
                    var Item = Regex.Match(Line.Value, Prefix + Queue);
                    if (!Item.Success)
                    {
                        Check(Regex.IsMatch(Line.Value, Prefix + Draw +
                            @"VSInvocations=\1 PSInvocations=\d+ " +
                            @"draws=[1-9]\d*" + End), "Malformed point draw.");
                        continue;
                    }
                    Check(Points && Pending < Invocations.Length &&
                        Number(Item, 2) == Pending && Number(Item, 3) <= 204,
                        "Unexpected point counter slot or vertex bound.");
                    ++Queued;
                    Invocations[Pending] = Item.Groups[1].Value;
                    Bounds[Pending++] = Number(Item, 3);
                }
                else if (Step == "Point statistics ")
                {
                    var Item = Regex.Match(Line.Value, Prefix + Result);
                    Check(Item.Success && Read < Pending &&
                        Number(Item, 1) == Read &&
                        Item.Groups[2].Value == Invocations[Read] &&
                        Item.Groups[3].Value == Invocations[Read] &&
                        ulong.TryParse(Item.Groups[5].Value, out ulong Count) &&
                        ulong.TryParse(Invocations[Read], out ulong Expected) &&
                        Count <= (decimal)Expected * Bounds[Read] &&
                        (Count == 0 || Item.Groups[4].Value != "0"),
                        "Invalid deferred point statistics.");
                    ++Read;
                }
                else if (Step == Event)
                {
                    Check(Read == Pending && Line.Value.EndsWith(Event,
                        StringComparison.Ordinal), "Missing point counters.");
                    Read = Pending = 0;
                }
                else
                {
                    Check(Pending == 0, "Point work outlived submission.");
                }
            }
            Check(Pending == 0 && Draws == VertexDispatches,
                "Incomplete point batch.");
            var Outputs = All(Queue + Next + Prefix +
                @"Point stream lanes=[124] bytes=(?<Bytes>[1-9]\d*)" +
                "(?:" + Next + Prefix + Api +
                @" CopySubresourceRegion bytes=(?<Part>[1-9]\d*))+" +
                Next + Prefix + @"Compute resident output offset=\d+ " +
                @"bytes=\k<Bytes> windows=1" + End);
            Check(Outputs.Count == Queued, "Missing local point output.");
            foreach (Match Output in Outputs)
            {
                long Bytes = Output.Groups["Part"].Captures.Cast<Capture>()
                    .Sum(Part => long.Parse(Part.Value));
                Check(Bytes == long.Parse(Output.Groups["Bytes"].Value),
                    "Incorrect local point copy length.");
            }
        }

        private void CheckWork()
        {
            if (Starts("pipeline.monolithic.creation_cache_control." +
                "compute_pipelines.duplicate_single_recreate_"))
            {
                // These are creation-only cases. Require both the original
                // reflected program and reuse, not a fictitious dispatch.
                int Explicit = Leaf.EndsWith("_explicit_caching") ? 1 : 0;
                var Original = Find("Compute profile=" + Profile +
                    " verified local=64,1,1 storage=1 ");
                var Hit = Find($"Compute template hit explicit={Explicit}" +
                    End);
                Check(Original.Success && Hit.Success &&
                    Original.Index < Hit.Index,
                    "Missing validated compute program or cache reuse.");
            }
            if (Starts("compute.pipeline.device_group."))
            {
                Check(Has("Compute uniform slot=") && Has(Submit) &&
                    StorageReads > 0, "Missing group dispatch or GPU output.");
                if (Leaf == "dispatch_base")
                {
                    Check(Has("vkCmdDispatchBase origin=.*[1-9]"),
                        "Missing nonzero dispatch origin.");
                }
                if (Leaf == "device_index")
                {
                    Check(Line("Single-device group shader index=0") &&
                        Has(Work + "2,4,1 ") && Line(Readback + 384) &&
                        Line(@"Transfer Copy source=\d+ destination=\d+ " +
                            "bytes=384"),
                        "Missing device index output or verification copy.");
                }
            }
            CheckPointStatistics();
            foreach (Match Draw in All(@"DrawInstanced groups=\d+,\d+,\d+ " +
                @"expected=(\d+) VSInvocations=(\d+)"))
            {
                Check(Draw.Groups[1].Value != "0" &&
                    Draw.Groups[1].Value == Draw.Groups[2].Value,
                    "Pipeline statistics do not match dispatch.");
            }
            bool Store =
                Is(@"^dEQP-VK\.image\.store\.with_format\.(1d|2d|3d|buffer)\." +
                "(r32_sfloat|r8g8b8a8_unorm)(_constant|_minalign)?$");
            bool Buffer =
                Is(@"^dEQP-VK\.compute\.pipeline\.basic\.(copy_ssbo|ssbo_rw)_");
            bool Push =
                Name == "dEQP-VK.pipeline.monolithic.push_constant.compute_pipeline.simple_test";
            if (Buffer || Push)
            {
                Check(Has(Submit) && Has(Buffer ? @"Compute inputs=[1-9]\d* " :
                    @"Compute inputs=\d+ push=1 "),
                        "Missing SSBO, push or submission.");
            }
            if (Store || Buffer || Push ||
                Name.Contains(".basic.max_local_size_"))
            {
                Check(StorageReads > 0 && StorageShaders > 0 && (!Points ||
                    (PixelShaders > 0 && Regex.IsMatch(Text,
                        @"PSInvocations=[1-9]\d*"))),
                    "Missing storage work or readback.");
            }
            CheckSubgroup();
            CheckComputeWork();
            CheckReplay();
            if (Is(
                @"^dEQP-VK\.binding_model\.descriptor_copy\.compute\.storage_(image|texel_buffer)_array2$"))
            {
                CheckStorageArray();
            }
            if (Store || CheckCompute || Starts("compute."))
            {
                Check(Shaders > 0 && (EmptyIndirect || (Completions > 0 &&
                    (Points ? VertexDispatches : Dispatches) > 0)),
                    "Missing reflected " + Profile +
                        ", native execution or completion.");
            }
        }

        private void CheckComputeWork()
        {
            if (Name == "dEQP-VK.pipeline.monolithic.push_constant.compute_pipeline.overwrite")
            {
                CheckCompute = true;
                CheckOverwrite();
                return;
            }
            if (Is(@"^dEQP-VK\.pipeline\.monolithic\.spec_constant\.compute\." +
                @"(basic|default_value)\.u?int16(_2)?(_packed)?$"))
            {
                CheckNarrowSpecialization();
                return;
            }
            if (Starts("ssbo.unsized_array_length."))
            {
                CheckCompute = true;
                CheckBatches();
                CheckArrayLength();
                return;
            }
            int Format = StorageFormat();
            if (Format != 0 &&
                Is(@"^dEQP-VK\.api\.image_clearing\.(core|dedicated_allocation)\." +
                @"clear_color_image\." +
                @"(2d|3d)\.optimal\.single_layer\.\w+_[us]int$"))
            {
                CheckIntegerClear(Format);
                return;
            }
            const string Access =
                @"^dEQP-VK\.binding_model\.shader_access\.primary_cmd_buf\.bind\.(with_template\.)?";
            bool Dynamic = Is(Access +
                @"(uniform|storage)_buffer_dynamic\.(compute|vertex|fragment)\..*" +
                @"\.offset_view_nonzero_dynamic_nonzero$");
            if (Dynamic ||
                Name.EndsWith(".basic.unbound_dynamic_buffer_descriptor_set"))
            {
                CheckDynamic();
                if (Dynamic && !Name.Contains(".compute."))
                {
                    return;
                }
            }
            bool Indirect =
                Is(@"^dEQP-VK\.compute\.pipeline\.indirect_dispatch\.(gen_in_compute|upload_buffer)\.") &&
                !Name.EndsWith("_device_address");
            bool Glsl =
                Is(@"^dEQP-VK\.glsl\.atomic_operations\.\w+_(un)?signed_compute(_shared)?$");
            bool Asm = Is(@"^dEQP-VK\.spirv_assembly\.instruction\.compute\." +
                @"(opatomic(_return_values|_storage_buffer)?\.|signed_op\.\w+atomic)");
            bool Atomic = Is(@"^dEQP-VK\.image\.atomic_operations\.\w+\." +
                @"(1d|2d|3d|1d_array|2d_array|cube|cube_array|buffer)\." +
                @"(no)?transfer\.normal_read\." +
                @"normal_img\.r32u?i_(end_result|intermediate_values)$");
            bool Qualifier =
                Is(@"^dEQP-VK\.image\.qualifiers\.(coherent|volatile)\.2d\.r32u?i$");
            bool Typed = Format != 0 &&
                Is(@"^dEQP-VK\.image\.(load_store|store)\." +
                @"with_format\.((1d|2d|cube)(_array)?|3d|buffer)\.\w+$");
            bool Lookup =
                Is(@"^dEQP-VK\.glsl\.opaque_type_indexing\.sampler\.const_(expression|literal)\." +
                @"compute\.[iu]sampler(1d|2d|3d|cube)(array)?$");
            bool Image = Atomic || Typed || Qualifier ||
                Is(@"\.basic\.(copy_image_to_ssbo|copy_ssbo_to_image|image_)");
            bool Layout = Is(@"^dEQP-VK\.memory_model\.shared\.[a-z_]+\.\d+$");
            if (Is(@"^dEQP-VK\.memory_model\." +
                @"(message_passing|write_after_read)\.core11\.u32\.coherent\." +
                @"fence_fence\.atomicwrite\.(device|workgroup)\." +
                @"payload_(local\.(buffer|image)|nonlocal\.workgroup)\." +
                @"guard_(local\.(buffer|image)|nonlocal\.workgroup)\.comp$"))
            {
                CheckCompute = true;
                CheckBatches();
                CheckFence();
                return;
            }
            bool Uniform =
                Name == "dEQP-VK.graphicsfuzz.two-nested-for-loops-with-returns";
            bool Arithmetic =
                Is(@"^dEQP-VK\.glsl\.builtin\.function\.common\." +
                @"(isnan|isinf|floatbitstouint|uintbitstofloat)\.(float|uint|u?vec[234])_highp_compute$");
            bool Group =
                Is(@"^dEQP-VK\.(graphicsfuzz\.([^.]*barrier[^.]*|loops-breaks-returns)|" +
                @"compute\.pipeline\.basic\.(branch_past_barrier|shared_var_\w+)|" +
                @"spirv_assembly\.instruction\.compute\.workgroup_memory\.(float32|int32|uint32))$");
            bool Views = Is(Access +
                "((combined_image_sampler|sampler)_(im)?mutable|storage_image|" +
                @"(uniform|storage)_texel_buffer)\.compute\..*\.(offset_(non)?zero|" +
                "((1d|2d|cube)(_array)?|3d)(_base_(slice|mip))?)$");
            bool Extra =
                Is(@"^dEQP-VK\.(compute\.pipeline\.builtin_var\.|pipeline\.monolithic\." +
                @"spec_constant\.compute\.|spirv_assembly\.instruction\.compute\.(multiple_shaders|" +
                @"pointer_parameter|empty_struct|variable_init\.private)\.)");
            bool Bounds = Starts("robustness.buffer_access.compute.") &&
                !Name.Contains(".r64_");
            bool Size =
                Is(@"^dEQP-VK\.image\.image_size\.(1d|2d|3d|1d_array|2d_array|cube|cube_array|buffer)\." +
                @"(readonly|writeonly|readonly_writeonly)_\d+(x\d+){0,2}$");
            bool Limits =
                Starts("pipeline.monolithic.descriptor_limits.compute_shader.");
            if (!Indirect && !Dynamic && !Glsl && !Asm && !Image && !Group &&
                !Views &&
                !Extra && !Bounds && !Limits && !Size && !Lookup && !Layout &&
                !Arithmetic && !Uniform &&
                    !Starts("compute.pipeline.basic.")) { return; }
            CheckCompute = true;
            if (Name.EndsWith(".basic.empty_shader"))
            {
                return;
            }

            // Shared, buffer and image atomics, barriers and storage fences.
            bool Pair = Name.EndsWith(".basic.write_ssbo_array");
            bool Shared = Name.Contains(".basic.shared_var_");
            bool Workgroup = Group && Starts("spirv_assembly.");
            bool Returns = Name.Contains(".opatomic_return_values.");
            // CS5 implements atomic loads with a zero-add on the input
            // UAV, in addition to the UAV receiving the loaded words.
            bool Load = Asm && Leaf == "load";
            bool TwoOutputs = Load || Returns ||
                (Glsl && !Leaf.EndsWith("_shared"));
            bool LocalBarrier = Group && Starts("graphicsfuzz.") &&
                Has("SM5 local barriers=") && Has("D3D11 native UAVs=");
            // An alias replay shader can be compiled without being used.
            // Select the proof by actual UAV binding, not compilation alone.
            bool Native = Model == "5_0" && (Indirect || Pair || Shared ||
                Load ||
                Is(@"\.basic\.(atomic_barrier_sum_small|shared_atomic_op_.+|ssbo_(cmd|local)_" +
                    "barrier_.+|indirect_after_base_dispatch|" +
                    "empty_workgroup_.+)$") ||
                LocalBarrier || ((Layout || Workgroup || TwoOutputs || Asm) &&
                    Has("D3D11 native UAVs=")));
            string Plan = Layout ? "0 0 0 1 1" :
                Glsl ? (Leaf.EndsWith("_shared") ?
                    "3 0 0 2 0" : "0 3 0 0 0") :
                Atomic ? "0 0 1 0 0" : Qualifier ? "0 0 0 2 1" :
                Name.Contains(".spec_constant.compute.local_size.") ?
                    "1 0 0 2 1" :
                Name.Contains(".basic.image_atomic_op_") ? "0 0 1 1 1" :
                Name.Contains(".basic.shared_atomic_op_") ? "1 0 0 1 0" :
                Name.EndsWith(".basic.atomic_barrier_sum_small") ? "3 0 0 2 0" :
                Name.Contains(".basic.ssbo_local_barrier_") ? "0 0 0 2 1" :
                Name.EndsWith(".basic.branch_past_barrier") ? "0 0 0 1 0" :
                Indirect || Asm ||
                    Is(@"\.basic\.(ssbo_cmd_barrier_|image_barrier_|" +
                    "indirect_after_base_dispatch|empty_workgroup_)") ?
                        "0 1 0 0 0" : null;
            if (Native)
            {
                if (!LocalBarrier)
                {
                    CheckNativeGroup(Pair ? "0 0 0 0 0" : Shared || Workgroup ?
                        "0 0 0 1 0" : Plan, Pair, TwoOutputs);
                }
                if (TwoOutputs)
                {
                    CheckAtomicOutputs(Glsl, Load);
                }
            }
            else if (Plan != null)
            {
                Check(Count("SM4 ordered sharedAtomics=") == 1 &&
                    Line("SM4 ordered " + Synchronization(Plan) +
                        @" lanes=[1-9]\d* batch=\d+") &&
                    Line("Compute profile=.* phases=1") &&
                    (!Points || Has($"Graphics profile={Worker} verified ")),
                    "Missing ordered atomics or barrier phases.");
            }
            Check(StorageShaders > 0 && (!Points || PixelShaders > 0),
                "Missing reflected storage pipeline.");
            if (Indirect)
            {
                CheckIndirect();
                if (EmptyIndirect)
                {
                    return;
                }
            }
            CheckBatches();
            if (Asm && Name.Contains(".opatomic_storage_buffer."))
            {
                CheckStorageAtomic(Native);
            }
            if (Layout)
            {
                CheckSharedLayout(Native); return;
            }
            if (Arithmetic)
            {
                var Vector = Regex.Match(Name, "vec([234])_");
                int Width = Vector.Success ? Number(Vector, 1) : 1;
                int Bytes = Width == 3 ? 1600 : 400 * Width;
                Check(Line(@"DXBC \w+ words=t0") &&
                    Line("Compute output set=0 binding=1 bytes=" + Bytes),
                    "Missing FP32 input or storage output.");
                SingleGrid(100, 1, 100 * Width, Bytes,
                    DirectVertex: Width == 1);
                return;
            }
            if (Uniform)
            {
                string Grid = Model == "5_0" ? "7,3,4" : "7,12,1";
                string Execution = Points ? DrawGrid("7,3,4", 84, 84, false) :
                    $"Dispatch groups={Grid} first=0 logical=7 plane=0/4 planes=4 stripes=1" + Then + Event;
                Check(StorageReads == 1 && Line(Work +
                    "7,3,4 passes=1 batch=0" + Then +
                    Execution + Then + Readback + 44 + Then + Submit + 1),
                    "Missing uniform invocation grid or storage output.");
            }
            if (Size)
            {
                CheckDimensions(); return;
            }
            if (Bounds)
            {
                CheckBounds(); return;
            }
            if (Limits)
            {
                CheckDescriptorLimit(); return;
            }
            if (Batches > 0 || Views || Extra || Group || Typed || Lookup)
            {
                int Completed = Count(Command +
                    @" groups=[1-9]\d*,[1-9]\d*,[1-9]\d* [^\r\n]+" +
                    Then + Event + End);
                Check(Completed >= StorageReads && Completed == Calls,
                    "Missing completion after native execution.");
            }
            if (Name.Contains(".basic.empty_workgroup_"))
            {
                string Grid = Leaf.Split('_').Last() switch
                {
                    "all" => "0,0,0", "x" => "0,2,3", "y" => "2,0,3", "z" =>
                        "2,3,0",
                    _ =>
                        throw new InvalidOperationException(
                            "Unknown empty grid.")
                };
                Check(Submitted == 1 && Line("Empty dispatch groups=" + Grid),
                    "Missing empty direct grid or following work.");
            }
            if (Lookup)
            {
                CheckLookups();
            }
            if (Group)
            {
                CheckGroup(Native);
            }
            if (Is(@"\.basic\.max_local_size_[xyz]$"))
            {
                int Side = Leaf.EndsWith("z") ? 64 : Model == "5_0" ? 1024 :
                    768;
                string Local = Leaf.EndsWith("x") ? $"{Side},1,1" :
                    Leaf.EndsWith("y") ? $"1,{Side},1" : "1,1,64";
                Check(Has(
                    $"Compute profile={Profile} verified local={Local} ") &&
                    Line(Readback + Side * 4),
                        "Missing full-size workgroup or output.");
            }
            if (Views)
            {
                CheckViews();
            }
            if (Extra)
            {
                CheckTranslation();
            }
            Check((!Pair || Has("SM4 descriptor array elements=2")) &&
                (Native || (!Pair &&
                    !Name.EndsWith(".basic.webgl_spirv_loop")) ||
                    Has("SM4 private storage words forwarded")),
                        "Missing private word forwarding.");
            bool Replay = (!Native && (Glsl || Returns || Pair)) ||
                (Atomic && Leaf.EndsWith("_intermediate_values"));
            Check(StorageReads > 0 && Completions >= StorageReads &&
                Calls >= StorageReads &&
                (!Points || Regex.IsMatch(Text, @"PSInvocations=[1-9]\d*")) &&
                (!Replay || Line("Compute storage passes=2")),
                "Missing native storage execution, passes or readback.");
            if (Name.EndsWith(".basic.indirect_after_base_dispatch"))
            {
                Check(Submitted == 2 && Has("vkCmdDispatchBase origin=2,3,4" +
                    Any +
                    "readback bytes=4" + End + Any + Prefix +
                        "Dispatch indirect offset=0 groups=3,3,1" +
                    Any + Prefix + Work + "3,3,1 "),
                        "Missing base or following indirect command.");
            }
            Check(!Is(@"\.basic\.(ssbo_cmd|image)_barrier_") || Submitted == 2,
                "Missing dependent dispatch.");
            if (Image) { CheckImage(Format, Atomic, Typed); }
        }

        private void CheckTranslation()
        {
            if (Starts("spirv_assembly.instruction.compute." +
                "variable_init.private."))
            {
                // Each invocation copies one initialized object. All five
                // layouts fill the same 128 FP32 words without any inputs.
                int Words = Leaf switch
                {
                    "float" => 1,
                    "vec4" => 4,
                    "matrix" or "floatarray" => 8,
                    "struct" => 16,
                    _ => throw new InvalidOperationException(
                        "Unknown private initializer.")
                };
                string Result = Node["Result"].InnerText;
                Check(Result == "Output match with expected" &&
                    !Has("Storage input binding=") &&
                    Line("Compute output set=0 binding=0 bytes=512"),
                    "Missing private initialization output or comparison.");
                SingleGrid(128 / Words, 1, 128, 512, DirectVertex: Words == 1);
            }
            string Plan = Name.Contains(".pointer_parameter.param_to_") ?
                "calls expanded=2 aliased=1" :
                Name.Contains(".empty_struct.copying.") ?
                    "composite storage leaves=2" :
                Name.EndsWith(".variable_init.private.floatarray") ?
                    "composite storage leaves=8" :
                Is(@"\.multiple_shaders\.shader.$") ?
                    "compute entries=3 functions=1/3 .*" :
                Name.EndsWith(".same_id.test") ?
                    "specialization shared IDs remapped=2" :
                Name.Contains(".spec_constant.compute.local_size.") ?
                    "shared allocation bytes=4 capacity=32768" : null;
            Check(Plan == null || Line("SM4 " + Plan),
                "Missing entry selection, copy, alias or specialization.");
        }
    }
}
