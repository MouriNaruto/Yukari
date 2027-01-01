/*
 * PROJECT:    Yukari
 * FILE:       Shader.cpp
 * PURPOSE:    SPIR-V modules, graphics translation and compute pipelines
 *
 * LICENSE:    The MIT License
 */

#include "Graphics.h"
#include "ViewMapping.h"
#include "ScalarMath.h"
#include <spirv_hlsl.hpp>
#include "BufferArrays.h"
#include "IntegerDivision.h"
#include "Integer16.h"
#include "TileExchange.h"
#include "TileRows.h"
#include "PhaseLoops.h"
#include "PairedLanes.h"
#include "WorkgroupMemory.h"
#include "ComputeRange.h"
#include "ComputeSelections.h"
#include "VectorComponents.h"
#include "BFloatStorage.h"
#include "ComputeCalls.h"
#include "BlockCopies.h"
#include "GraphicsReads.h"
#include "Coverage.h"
#include "PointSampling.h"
#include "ShadowOperands.h"
#include "StageInterface.h"
#include "FineDerivatives.h"
#include "FragmentLoops.h"
#include "LoopSampling.h"
#include "FragmentStore.h"
#include "VertexStore.h"
#include "LineRaster.h"
#include <bit>
#include <cstring>
#include <cwchar>

namespace
{
    VkFormat StorageFormat(spv::ImageFormat Format);
    VkImageViewType ViewType(spv::Dim Dimension, bool Array);

    // A combined descriptor also supplies separate image and sampler
    // variables. Cross indexes the entire register mapping by set/binding,
    // so give each such variable a distinct translation-only key after
    // resolving its original descriptor and array element.
    bool MapDescriptor(
        spirv_cross::CompilerHLSL& Compiler,
        uint32_t Id,
        VkDescriptorType Actual,
        VkDescriptorType Expected,
        spirv_cross::HLSLResourceBinding& Map)
    {
        if (Actual == Expected)
        {
            return true;
        }
        if (Actual != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
            (Expected != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE &&
                Expected != VK_DESCRIPTOR_TYPE_SAMPLER))
        {
            return false;
        }
        Map.desc_set = Yukari::SetCount + 3;
        Map.binding = Id;
        Compiler.set_decoration(Id, spv::DecorationDescriptorSet, Map.desc_set);
        Compiler.set_decoration(Id, spv::DecorationBinding, Map.binding);
        return true;
    }
}

struct VkShaderModule_T
{
    uint64_t Identity = Yukari::NewCacheIdentity();
    size_t WordCount = 0;
    uint32_t CaptureIndex = UINT32_MAX;

    uint32_t* Words()
    {
        return reinterpret_cast<uint32_t*>(this + 1);
    }

    // Bound the instruction stream before lowering. The input format follows
    // the linked parser; translation checks the selected entry's operations.
    static bool CheckModule(
        uint32_t const* Words,
        size_t Count)
    {
        constexpr uint32_t FirstVersion = 0x00010000;
        constexpr uint32_t MaximumIdBound = 0x3fffff;
        uint32_t Version = Words[1];
        uint32_t Bound = Words[3];
        if (Version < FirstVersion ||
            Version > spv::Version ||
            (Version & 0xff) ||
            !Bound || Bound > MaximumIdBound || Words[4])
        {
            return false;
        }
        bool Capability = false;
        bool MemoryModel = false;
        bool Entry = false;
        for (size_t Offset = 5; Offset < Count;)
        {
            auto Code = Words + Offset;
            auto Length = Code[0] >> spv::WordCountShift;
            auto Op = static_cast<spv::Op>(Code[0] & spv::OpCodeMask);
            if (!Length || Length > Count - Offset)
            {
                return false;
            }
            if (Op == spv::OpCapability)
            {
                if (Length != 2)
                {
                    return false;
                }
                Capability = true;
            }
            else if (Op == spv::OpExtension)
            {
                if (Length < 2 || (Code[Length - 1] >> 24))
                {
                    return false;
                }
            }
            else if (Op == spv::OpMemoryModel)
            {
                if (MemoryModel || Length != 3 ||
                    Code[1] != spv::AddressingModelLogical ||
                    Code[2] != spv::MemoryModelGLSL450)
                {
                    return false;
                }
                MemoryModel = true;
            }
            else if (Op == spv::OpEntryPoint)
            {
                if (Length < 4 || !Code[2] || Code[2] >= Bound ||
                    !::memchr(Code + 3, 0, (Length - 3) * sizeof(uint32_t)))
                {
                    return false;
                }
                Entry |= Code[1] == spv::ExecutionModelGLCompute ||
                    Code[1] == spv::ExecutionModelVertex ||
                    Code[1] == spv::ExecutionModelFragment;
            }
            else if (Op == spv::OpExecutionMode ||
                Op == spv::OpExecutionModeId)
            {
                if (Length < 3 || !Code[1] || Code[1] >= Bound)
                {
                    return false;
                }
                if (Code[2] == spv::ExecutionModeLocalSizeId)
                {
                    if (Op != spv::OpExecutionModeId || Length != 6)
                    {
                        return false;
                    }
                    for (uint32_t Index = 3; Index < Length; ++Index)
                    {
                        if (!Code[Index] || Code[Index] >= Bound)
                        {
                            return false;
                        }
                    }
                }
                else if (Code[2] == spv::ExecutionModeLocalSize &&
                    (Op != spv::OpExecutionMode || Length != 6))
                {
                    return false;
                }
            }
            Offset += Length;
        }
        return Capability && MemoryModel && Entry;
    }

    static bool HasIndependentInvocations(std::vector<uint32_t> const& Code,
        bool& Private)
    {
        for (size_t Offset = 5; Offset < Code.size();)
        {
            uint32_t Length = Code[Offset] >> 16;
            uint32_t Opcode = Code[Offset] & 0xffff;
            if (!Length || Length > Code.size() - Offset ||
                Opcode == spv::OpControlBarrier ||
                Opcode == spv::OpMemoryBarrier)
            {
                return false;
            }
            if (Opcode == spv::OpVariable)
            {
                if (Length < 4 || Code[Offset + 3] == spv::StorageClassWorkgroup)
                {
                    return false;
                }
                Private |= Code[Offset + 3] == spv::StorageClassPrivate;
            }
            Offset += Length;
        }
        return true;
    }
};

namespace Yukari
{
    // Supply a second hardware blend source without changing the Vulkan
    // output. Match the pinned Cross output ABI, not application identifiers.
    static bool AddBlendAlpha(std::string& Source)
    {
        auto Output = Source.find("struct SPIRV_Cross_Output");
        auto Open = Source.find('{', Output);
        auto End = Source.rfind("return stage_output;");
        if (Open == std::string::npos || End == std::string::npos ||
            End <= Open || Source.find("SV_Target1") != std::string::npos)
        {
            return false;
        }
        std::string Name = "YukariBlend";
        while (Source.find(Name) != std::string::npos)
        {
            Name += '_';
        }
        Source.insert(End, "stage_output." + Name + "Alpha = " +
            Name + "Value.wwww;\n    ");
        Source.insert(Open + 1, "\n    float4 " + Name +
            "Alpha : SV_Target1;");
        Source.insert(0, "cbuffer " + Name + "Block : register(b" +
            std::to_string(BlendSlot) + ") { float4 " + Name + "Value; };\n");
        return true;
    }

    // FXC can report X4000 for a function ending in two exhaustive
    // returns. Make the fall-through arm explicit only when the preceding
    // top-level if ends with an unconditional return (Cross indentation).
    static void MakeTailExplicit(std::string& Source)
    {
        constexpr char Tail[] = "\n    }\n    return ";
        size_t Start = 0;
        while ((Start = Source.find(Tail, Start)) != std::string::npos)
        {
            auto End = Source.find(';', Start);
            auto Open = Source.rfind("\n    {\n", Start);
            auto Last = Source.rfind("\n        return ", Start);
            auto Head = Open == std::string::npos ? Open :
                Source.rfind("\n    if (", Open);
            if (Head != std::string::npos && Source.find('\n', Head + 1) == Open &&
                Last != std::string::npos && Last > Open &&
                Source.find(';', Last) == Start - 1 &&
                End != std::string::npos && !Source.compare(End, 3, ";\n}"))
            {
                Source.insert(End + 1, "\n    }");
                Source.insert(Source.find("return ", Start),
                    "else\n    {\n        ");
                Trace("SM4 explicit conditional return");
            }
            Start += sizeof(Tail) - 1;
        }
    }

    // SM4 cannot dynamically address SRVs. Lower paired Texture2D.Sample
    // accesses to a GPU switch with literal resource indices. Arrays that
    // exceed the available sampler slots must share a native sampler state
    // (checked at draw time).
    static bool LowerPixelArray(std::string& Source, uint32_t Slot,
        uint32_t First, uint32_t Count)
    {
        auto Id = std::to_string(Slot);
        auto Name = "YukariTextures" + Id;
        auto State = "_" + Name + "_sampler";
        bool Shared = First + Count > SamplerSlots;
        // Small, statically indexed arrays can use the original SM4
        // texture and sampler arrays, including explicit LOD instructions.
        if (!Shared && Source.find("].Sample(" + State + "[") ==
            std::string::npos)
        {
            return true;
        }
        auto Length = "[" + std::to_string(Count) + "]";
        auto Texture = "Texture2D<float4> " + Name + Length +
            " : register(t" + std::to_string(First) + ");\n";
        auto Sampler = "SamplerState " + State + Length +
            " : register(s" + std::to_string(Shared ? Slot : First) + ");";
        auto Start = Source.find(Texture + Sampler);
        if (Start == std::string::npos)
        {
            return false;
        }
        auto Call = "YukariSample" + Id;
        auto Position = Start + Texture.size() + Sampler.size();
        uint32_t Calls = 0;
        while ((Position = Source.find(Name + "[", Position)) !=
            std::string::npos)
        {
            auto Begin = Position + Name.size() + 1;
            auto End = Source.find(']', Begin);
            if (End == std::string::npos || End <= Begin ||
                Source.find_first_of("[;\n", Begin) < End)
            {
                return false;
            }
            auto Index = Source.substr(Begin, End - Begin);
            auto Pair = "].Sample(" + State + "[" + Index + "], ";
            if (Source.compare(End, Pair.size(), Pair))
            {
                return false;
            }
            auto Replacement = Call + "(uint(" + Index + "), ";
            Source.replace(Position, End + Pair.size() - Position, Replacement);
            Position += Replacement.size();
            ++Calls;
        }
        if (!Calls)
        {
            return false;
        }
        // Evaluate the implicit gradients in the original control flow,
        // before branching. The chosen SRV still supplies the LOD scale.
        std::string Body = Shared ? "SamplerState " + State +
            " : register(s" + Id + ");" : Sampler;
        Body += "\nfloat4 " + Call + "(uint Index, float2 UV)\n{\n"
            "    float2 X = ddx(UV), Y = ddy(UV);\n"
            "    [branch] switch (Index)\n    {\n";
        for (uint32_t I = 0; I < Count; ++I)
        {
            auto N = std::to_string(I);
            Body += "    case " + N + "u: return " + Name + "[" + N +
                "].SampleGrad(" + State + (Shared ? "" : "[" + N + "]") +
                ", UV, X, Y);\n";
        }
        Body += "    default: return 0.0f.xxxx;\n    }\n}\n";
        Source.replace(Start + Texture.size(), Sampler.size(), Body);
        Trace("SM4 pixel array first=%u count=%u samples=%u", First, Count,
            Calls);
        return true;
    }

    // D3D requires an increasing viewport. A negative Vulkan height
    // cancels Cross's Y reflection. Reverse depth independently about W/2.
    static bool ViewportTransform(
        std::string& Source,
        VkPipeline_T& Pipeline)
    {
        std::string Reflect = "gl_Position.y = -gl_Position.y;";
        auto At = Source.find(Reflect);
        if (At == std::string::npos)
        {
            return true;
        }
        std::string Flip = "gl_Position.z = gl_Position.w - gl_Position.z;\n";
        if (Pipeline.DynamicViewport)
        {
            Source.insert(At, "if (YukariReverseZ) " + Flip +
                "    if (!YukariReverseY) ");
            if (Pipeline.VertexBase)
            {
                std::string Item = "int SPIRV_Cross_BaseInstance;";
                auto Field = Source.find(Item);
                if (Field == std::string::npos)
                {
                    return false;
                }
                Source.insert(Field + Item.size(),
                    "\n    uint YukariReverseZ;\n    uint YukariReverseY;");
            }
            else
            {
                Source.insert(0, "cbuffer YukariViewport : register(b12) "
                    "{ uint2 YukariBase; uint YukariReverseZ; "
                    "uint YukariReverseY; };\n");
            }
            Pipeline.ViewportDirections = true;
        }
        else
        {
            if (Pipeline.Viewport.height < 0)
            {
                Source.erase(At, Reflect.size());
            }
            if (Pipeline.Viewport.minDepth > Pipeline.Viewport.maxDepth)
            {
                Source.insert(At, Flip);
            }
        }
        return true;
    }

    // System IDs consume VS input registers as well. If the vertex layout
    // leaves no room for SV_InstanceID, draw one instance at a time. Its
    // actual index is then the base instance already supplied in b12.
    static bool InstanceInput(std::string& Source, uint32_t Attributes,
        uint32_t Limit)
    {
        uint32_t Registers = std::popcount(Attributes);
        Registers += Source.find(" : SV_VertexID;") != std::string::npos;
        if (Registers < Limit)
        {
            return false;
        }
        std::string Field = "uint gl_InstanceIndex : SV_InstanceID;";
        auto At = Source.find(Field);
        std::string Read = "int(stage_input.gl_InstanceIndex) + ";
        auto Use = Source.find(Read + "SPIRV_Cross_BaseInstance;");
        if (At >= Use || Use == std::string::npos)
        {
            return false;
        }
        Source.erase(Use, Read.size());
        Source.erase(At, Field.size());
        Trace("Vertex input registers=%u instance from base", Limit);
        return true;
    }

    // FL10_0 has no portable BGRA input element. Fetch the four bytes
    // as RGBA and select the declared components at the VS boundary.
    static bool VertexOrder(std::string& Source, uint32_t Inputs)
    {
        for (uint32_t I = 0; Inputs && I < VertexSlots; ++I)
        {
            auto Start = Source.find("struct SPIRV_Cross_Input");
            auto End = Source.find('}', Start);
            auto Tag = " : TEXCOORD" + std::to_string(I) + ";";
            auto At = Source.find(Tag, Start);
            if (At >= End)
            {
                continue; // An unused attribute needs no conversion.
            }
            auto Name = Source.rfind(' ', At - 1);
            auto Field = Source.substr(Name + 1, At - Name - 1);
            // A single array semantic spans consecutive input locations.
            // Each element has its own Vulkan format, including when the
            // first element is RGBA and a later one is BGRA.
            auto Left = Field.find('[');
            uint32_t Count = 1;
            if (Left != std::string::npos)
            {
                char* Last = nullptr;
                Count = ::strtoul(Field.c_str() + Left + 1, &Last, 10);
                if (!Count || Count > VertexSlots - I ||
                    Last != Field.c_str() + Field.size() - 1 || *Last != ']')
                {
                    return false;
                }
                Field.resize(Left);
            }
            auto Mask = UINT32_MAX >> (32 - Count);
            if (!((Inputs >> I) & Mask))
            {
                continue;
            }
            auto Type = Source.rfind("float", Name);
            if (Type < Start || Type >= Name || Name - Type > 6)
            {
                return false;
            }
            auto Width = Name - Type == 5 ? 1 : Source[Name - 1] - '0';
            auto Read = " = stage_input." + Field;
            auto Use = Source.find(Read + ";", End);
            if (Use == std::string::npos || Width < 1 || Width > 4)
            {
                return false;
            }
            auto Begin = Source.rfind(' ', Use - 1) + 1;
            auto Target = Source.substr(Begin, Use - Begin);
            std::string Assign;
            for (uint32_t K = 0; K < Count; ++K)
            {
                auto Element = Left == std::string::npos ? "" :
                    "[" + std::to_string(K) + "]";
                bool Swap = (Inputs & (1u << (I + K))) != 0;
                Assign += (K ? "\n    " : "") + Target + Element + Read +
                    Element + std::string(Swap ? ".bgra" : ".rgba",
                        Width + 1) + ";";
                if (Swap)
                {
                    Trace("BGRA vertex location=%u components=%d", I + K,
                        Width);
                }
            }
            Source.replace(Begin, Use + Read.size() + 1 - Begin, Assign);
            Source.replace(Type, Name - Type, "float4");
            Inputs &= ~(Mask << I);
        }
        return true;
    }

    VkResult TranslateGraphics(
        NativeDevice const& Native,
        VkPipelineShaderStageCreateInfo const& Stage,
        VkPipelineLayout_T const& Layout,
        VkPipeline_T& Pipeline,
        VkPipelineCache Cache,
        uint64_t& FragmentInputs,
        ComPtr<ID3DBlob>& Code,
        GeneratedStages& Stages)
    {
        auto Module = FromHandle<VkShaderModule_T>(Stage.module);
        if (!Module || Stage.flags)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        bool Vertex = Stage.stage == VK_SHADER_STAGE_VERTEX_BIT;
        auto Model = Vertex ? spv::ExecutionModelVertex :
            spv::ExecutionModelFragment;
        try
        {
            BufferArrays Arrays;
            uint32_t HalfBlock = 0;
            auto Words = LowerShader(
                Module->Words(),
                Module->WordCount,
                Stage,
                Arrays,
                Layout.Device->Storage16,
                HalfBlock);
            if (Words.empty())
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            CollapseSwitches(Words);
            GraphicsReads Reads;
            Coverage Mask;
            bool Legacy = Native.Options.ShaderModel() == 40;
            // Writing SV_Coverage disables D3D alpha-to-coverage. Vulkan
            // intersects the two masks. Keep hardware alpha-to-coverage
            // and apply the shader mask per sample in this combination.
            bool ReplayMask = Legacy || Pipeline.AlphaToCoverage;
            bool Lines = !Pipeline.Discard &&
                Pipeline.RasterSamples == VK_SAMPLE_COUNT_4_BIT &&
                (Pipeline.Topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ||
                    Pipeline.Topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP);
            bool ReadMask = Native.Options.ShaderModel() < 50 ||
                (!Vertex && Lines && Coverage::CaptureLine(Words));
            if ((!Vertex && (ReplayMask || ReadMask) &&
                    !Mask.Lower(Words, ReadMask, ReplayMask)) ||
                !LowerComponents(Words, Model) ||
                !Arrays.Split(Words, false) ||
                !Reads.Lower(Words) ||
                (!Vertex && Native.Options.ShaderModel() < 50 &&
                    !FineDerivatives::Lower(Words)))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            ShadowOperands Shadows;
            if (!Shadows.Capture(Words))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            SampleCompiler Compiler(std::move(Words));
            Shadows.Pin(Compiler);
            if (Mask.Id())
            {
                Compiler.set_name(Mask.Id(), "YukariCoverage");
            }
            Arrays.Decorate(Compiler);
            Compiler.set_entry_point(Stage.pName, Model);
            if (!ApplySpecialization(Compiler, Stage.pSpecializationInfo))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            // Conservative D3D depth semantics can clamp the shader's
            // actual value. A regular depth output preserves that value
            // and simply forgoes the optional early rejection optimization.
            bool Early = !Vertex && Native.Options.ShaderModel() < 50 &&
                Compiler.get_execution_mode_bitset().get(
                    spv::ExecutionModeEarlyFragmentTests);
            if (!Vertex)
            {
                Compiler.unset_execution_mode(spv::ExecutionModeDepthGreater);
                Compiler.unset_execution_mode(spv::ExecutionModeDepthLess);
                if (Early)
                {
                    Compiler.unset_execution_mode(
                        spv::ExecutionModeEarlyFragmentTests);
                }
            }
            SeparateConstants(Compiler);
            auto Active = Compiler.ActiveVariables(Module->Words()[3]);
            // SM4/5 have no native view semantic. Keep ViewIndex out of
            // the interstage signature and read the per-draw view instead.
            uint32_t ViewId = 0;
            for (auto Id : Compiler.get_entry_point(Stage.pName, Model)
                .interface_variables)
            {
                if (Active.count(Id) && Compiler.get_decoration(Id,
                    spv::DecorationBuiltIn) == spv::BuiltInViewIndex)
                {
                    if (ViewId || !Layout.Device->Multiview)
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    ViewId = Id;
                    Active.erase(Id);
                    Compiler.unset_decoration(Id, spv::DecorationBuiltIn);
                    Compiler.set_name(Id, "YukariViewIndex");
                    Compiler.set_remapped_variable_state(Id, true);
                    Pipeline.ViewTable = true;
                }
            }
            bool Points = Pipeline.Topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
            bool Point = Vertex && Points && FragmentInputs != UINT64_MAX &&
                (FragmentInputs & (uint64_t(1) << PointLocation));
            // Cross also emits wrapper copies for inactive inputs. A dead
            // varying can displace SV_Position in the pixel signature even
            // though the linker removed that location from the vertex stage.
            if (!Vertex)
            {
                auto& Entry = Compiler.get_entry_point(Stage.pName, Model);
                for (auto Id : Entry.interface_variables)
                {
                    if (Points && Active.count(Id) &&
                        Compiler.get_decoration(Id, spv::DecorationBuiltIn) ==
                            spv::BuiltInPointCoord)
                    {
                        Compiler.unset_decoration(Id, spv::DecorationBuiltIn);
                        Compiler.set_decoration(Id, spv::DecorationLocation,
                            PointLocation);
                        Compiler.set_decoration(Id, spv::DecorationFlat);
                        Pipeline.ViewTable = true;
                        Point = true;
                    }
                    auto Storage = Compiler.get_storage_class(Id);
                    if (!Active.count(Id) &&
                        (Storage == spv::StorageClassInput ||
                            Storage == spv::StorageClassOutput))
                    {
                        Compiler.set_remapped_variable_state(Id, true);
                    }
                }
            }
            auto Resources = Compiler.get_shader_resources(Active);
            Compiler.set_enabled_interface_variables(Active);
            if (Vertex && Resources.stage_inputs.empty())
            {
                // A pipeline can declare a default vertex layout even when
                // all positions come from built-ins. No buffers are fetched.
                Pipeline.AttributeMask = 0;
                Pipeline.BgraInputs = 0;
                for (auto& End : Pipeline.AttributeEnd)
                {
                    End = 0;
                }
            }
            if (Resources.storage_buffers.size() > BindingCount ||
                Resources.storage_images.size() > 1)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            ResourceSlot ImageOutput;
            VkFormat ImageFormat = VK_FORMAT_UNDEFINED;
            if (!Resources.storage_images.empty())
            {
                auto const& Image = Resources.storage_images.front();
                auto const& Type = Compiler.get_type(Image.type_id);
                spirv_cross::HLSLResourceBinding Map = {};
                if (Vertex || !Resources.stage_outputs.empty() ||
                    !Resources.storage_buffers.empty() || Mask.Id() ||
                    !Type.array.empty() || Type.image.dim != spv::Dim2D ||
                    Type.image.ms || Type.image.arrayed ||
                    !Arrays.Locate(Compiler, Image.id, Layout, ImageOutput,
                        Map))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                auto const& Binding = Layout.Sets[ImageOutput.Set].Bindings[
                    ImageOutput.Binding];
                ImageFormat = ::StorageFormat(Type.image.format);
                if (!(Binding.stageFlags & Stage.stage) ||
                    Binding.descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
                    (ImageFormat != VK_FORMAT_R8G8B8A8_UINT &&
                        ImageFormat != VK_FORMAT_R32G32_UINT &&
                        ImageFormat != VK_FORMAT_R32_UINT))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                ImageOutput.Image = 1;
                Compiler.set_name(Image.id, "YukariBinding0");
                Map.stage = Model;
                Map.uav.register_binding = 0;
                Compiler.add_hlsl_resource_binding(Map);
            }
            for (auto const& Input : Resources.subpass_inputs)
            {
                auto Index = spv::DecorationInputAttachmentIndex;
                auto N = Compiler.get_decoration(Input.id, Index);
                auto const& Type = Compiler.get_type(Input.type_id);
                ResourceSlot Slot;
                spirv_cross::HLSLResourceBinding Map = {};
                if (Vertex || N >= InputAttachments ||
                    !Type.array.empty() || !Compiler.has_decoration(Input.id,
                        Index) || Pipeline.LoadCount >= InputAttachments ||
                    !Arrays.Locate(Compiler, Input.id, Layout, Slot, Map))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                auto& Info = Layout.Sets[Slot.Set].Bindings[Slot.Binding];
                if (!(Info.stageFlags & Stage.stage) ||
                    Info.descriptorType != VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                // Separate depth and stencil descriptors may refer to
                // the same input attachment index.
                Slot.Image = N;
                Pipeline.Loads[Pipeline.LoadCount] = Slot;
                Map.stage = Model;
                Map.srv.register_binding = FirstAttachment +
                    Pipeline.LoadCount++;
                Compiler.add_hlsl_resource_binding(Map);
            }
            if (!Resources.push_constant_buffers.empty())
            {
                if (!(Layout.PushStages & Stage.stage))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                spirv_cross::HLSLResourceBinding Push = {};
                Push.stage = Model;
                Push.desc_set =
                    spirv_cross::ResourceBindingPushConstantDescriptorSet;
                Push.binding = spirv_cross::ResourceBindingPushConstantBinding;
                Push.cbv.register_binding = PushSlot;
                Compiler.add_hlsl_resource_binding(Push);
            }
            // Independent sampler registers grow down from s15. Paired
            // samplers grow up with their SRVs within this shader stage.
            for (auto const& State : Resources.separate_samplers)
            {
                ResourceSlot Slot;
                spirv_cross::HLSLResourceBinding Map = {};
                if (!Arrays.Locate(Compiler, State.id, Layout, Slot, Map) ||
                    !Compiler.get_type(State.type_id).array.empty())
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                auto& Binding = Layout.Sets[Slot.Set].Bindings[Slot.Binding];
                if (!(Binding.stageFlags & Stage.stage) ||
                    !::MapDescriptor(Compiler, State.id, Binding.descriptorType,
                        VK_DESCRIPTOR_TYPE_SAMPLER, Map))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                auto Slots = Pipeline.Samplers;
                uint32_t N = 0;
                while (N < Pipeline.SamplerCount && (Slots[N].Set != Slot.Set ||
                    Slots[N].Binding != Slot.Binding ||
                    Slots[N].Element != Slot.Element))
                {
                    ++N;
                }
                if (N + Pipeline.PairedEnd >= SamplerSlots)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                if (N == Pipeline.SamplerCount)
                {
                    Slots[Pipeline.SamplerCount++] = Slot;
                }
                Map.stage = Model;
                Map.sampler.register_binding = SamplerSlots - 1 - N;
                Compiler.add_hlsl_resource_binding(Map);
            }
            ResourceSlot Buffers[BindingCount];
            uint32_t Raw = 0;
            for (auto const& Block : Resources.storage_buffers)
            {
                auto& Slot = Buffers[Raw];
                spirv_cross::HLSLResourceBinding Map = {};
                if (!Arrays.Locate(Compiler, Block.id, Layout, Slot, Map) ||
                    !Compiler.get_type(Block.type_id).array.empty())
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                auto& Binding = Layout.Sets[Slot.Set].Bindings[Slot.Binding];
                if (!(Binding.stageFlags & Stage.stage) ||
                    BufferType(Binding.descriptorType) !=
                        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Slot.Half = Block.base_type_id == HalfBlock;
                Map.stage = Model;
                Map.uav.register_binding = Raw;
                Compiler.set_name(Block.id,
                    "YukariBinding" + std::to_string(Raw++));
                Compiler.add_hlsl_resource_binding(Map);
            }
            for (uint32_t Kind = 0; Kind < 3; ++Kind)
            {
                auto const& List = Kind == 2 ? Resources.separate_images :
                    Kind ? Resources.sampled_images : Resources.uniform_buffers;
                for (auto const& Resource : List)
                {
                    ResourceSlot Source;
                    spirv_cross::HLSLResourceBinding Map = {};
                    if (!Arrays.Locate(Compiler, Resource.id, Layout, Source,
                        Map))
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    auto Set = Source.Set;
                    auto Binding = Source.Binding;
                    auto const& DataType = Compiler.get_type(Resource.type_id);
                    bool Texel = Kind && DataType.image.dim == spv::DimBuffer;
                    if (Kind && DataType.image.dim == spv::DimCube &&
                        DataType.image.arrayed && !Layout.Device->CubeArrays)
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    bool Storage = Kind == 2 &&
                        Reads.Storage(Resource.base_type_id);
                    auto Type = !Kind ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER :
                        Texel ? (Storage ?
                            VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER :
                            VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER) :
                        Storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
                        Kind == 2 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE :
                        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                    auto const& Array = DataType.array;
                    if (!Array.empty() && (!Kind || Array.size() != 1 ||
                        !Array[0] || !DataType.array_size_literal[0]))
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    auto const& Info = Layout.Sets[Set].Bindings[Binding];
                    uint32_t Length = Array.empty() ? 1 : Array[0];
                    if (!::MapDescriptor(Compiler, Resource.id,
                        BufferType(Info.descriptorType), Type, Map) ||
                        !(Info.stageFlags & Stage.stage) ||
                        Length > Info.descriptorCount ||
                        (Length > 1 && (Kind != 1 || Texel ||
                            DataType.image.ms || Length > ArrayTextures)))
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    // SM4 has separate register spaces, but no descriptor
                    // sets. Share a compact slot for each active pair.
                    auto Slots = Kind ? Pipeline.Samples : Pipeline.Uniforms;
                    auto& Count = Kind ? Pipeline.SampleCount :
                        Pipeline.UniformCount;
                    uint32_t Slot = 0;
                    while (Slot < Count && (Slots[Slot].Set != Set ||
                        Slots[Slot].Binding != Binding ||
                        Slots[Slot].Element != Source.Element))
                    {
                        ++Slot;
                    }
                    if (Slot >= (Kind ? SamplerSlots : BindingCount))
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    bool NewSlot = Slot == Count;
                    if (NewSlot)
                    {
                        Slots[Count++] = Source;
                    }
                    if (Kind && DataType.image.ms)
                    {
                        Pipeline.Multisampled |= 1u << Slot;
                    }
                    if (Kind == 2)
                    {
                        auto View = ::ViewType(DataType.image.dim,
                            DataType.image.arrayed);
                        if (!Texel && View == VK_IMAGE_VIEW_TYPE_MAX_ENUM)
                        {
                            return VK_ERROR_FEATURE_NOT_PRESENT;
                        }
                        Pipeline.Dimensions[Slot] = View;
                        if (NewSlot && Info.descriptorType ==
                            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
                        {
                            Pipeline.SeparateImages |= 1u << Slot;
                        }
                        if (Storage)
                        {
                            Pipeline.SampleFormats[Slot] = ::StorageFormat(
                                Reads.Format(Resource.base_type_id));
                            if (!Pipeline.SampleFormats[Slot])
                            {
                                return VK_ERROR_FEATURE_NOT_PRESENT;
                            }
                        }
                    }
                    Map.stage = Model;
                    Map.cbv.register_binding = Slot;
                    if (!Kind && !Compiler.MapUniform(Resource, Map))
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    Map.srv.register_binding = Slot;
                    Map.sampler.register_binding = Slot;
                    if (Length > 1)
                    {
                        if (!NewSlot)
                        {
                            if (Pipeline.ArrayLength[Slot] != Length ||
                                Pipeline.ArrayBase[Slot] != Slot)
                            {
                                return VK_ERROR_FEATURE_NOT_PRESENT;
                            }
                            Compiler.set_name(Resource.id,
                                "YukariTextures" + std::to_string(Slot));
                            Compiler.add_hlsl_resource_binding(Map);
                            continue;
                        }
                        if (Length > ArrayTextures - Pipeline.ArrayCount)
                        {
                            return VK_ERROR_FEATURE_NOT_PRESENT;
                        }
                        // Reserve the complete paired t/s range. Larger
                        // arrays use high SRVs and an interned shared state.
                        auto First = Slot;
                        if (Length > SamplerSlots - Slot)
                        {
                            if (Vertex || DataType.image.dim != spv::Dim2D ||
                                DataType.image.arrayed)
                            {
                                return VK_ERROR_FEATURE_NOT_PRESENT;
                            }
                            First = SamplerSlots + Pipeline.ArrayCount;
                        }
                        else
                        {
                            for (uint32_t I = 1; I < Length; ++I)
                            {
                                Slots[Count++].Set = SetCount;
                            }
                        }
                        Pipeline.ArrayBase[Slot] = First;
                        Pipeline.ArrayLength[Slot] = Length;
                        Pipeline.ArrayCount += Length;
                        Map.srv.register_binding = First;
                        Compiler.set_name(Resource.id,
                            "YukariTextures" + std::to_string(Slot));
                    }
                    else if (Kind && Pipeline.ArrayLength[Slot])
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    if (Kind == 1 && !Texel)
                    {
                        auto End = Slot + (Pipeline.ArrayBase[Slot] >=
                            SamplerSlots ? 1u : Length);
                        Pipeline.PairedEnd = std::max(Pipeline.PairedEnd, End);
                        if (Pipeline.PairedEnd + Pipeline.SamplerCount >
                            SamplerSlots)
                        {
                            return VK_ERROR_FEATURE_NOT_PRESENT;
                        }
                    }
                    Compiler.add_hlsl_resource_binding(Map);
                }
            }
            auto Common = Compiler.get_common_options();
            Common.vertex.flip_vert_y = true;
            // Avoid FXC X4000 on control flow with undefined paths (e.g.
            // switch without default). Defined SPIR-V values are unchanged.
            Common.force_zero_initialized_variables = true;
            Compiler.set_common_options(Common);
            auto Options = Compiler.get_hlsl_options();
            Options.shader_model = Native.Options.ShaderModel();
            Options.force_storage_buffer_as_uav = true;
            // PointSize has no rasterization effect for triangle primitives.
            Options.point_size_compat = true;
            Options.flatten_matrix_vertex_input_semantics = true;
            constexpr auto Base =
                spirv_cross::HLSL_AUX_BINDING_BASE_VERTEX_INSTANCE;
            if (Vertex)
            {
                Options.support_nonzero_base_vertex_base_instance = true;
                Compiler.set_hlsl_aux_buffer_binding(Base, VertexBaseSlot, 0);
            }
            Compiler.set_hlsl_options(Options);
            std::string Source;
            if (!Compiler.Translate(Resources, Pipeline, Source) ||
                !Shadows.Restore(Compiler, Source) ||
                !PackInterface(Compiler, Resources.stage_inputs, Source,
                    true, false, Vertex ? nullptr : &FragmentInputs,
                    Point && !Vertex) ||
                !PackInterface(Compiler, Resources.stage_outputs, Source,
                    false, !Vertex, Vertex ? &FragmentInputs : nullptr,
                    Point && Vertex) ||
                (Vertex && !VertexOrder(Source, Pipeline.BgraInputs)) ||
                (Legacy && !Vertex && !Coverage::Loads(Source)))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (ViewId)
            {
                Source.insert(0, "#define " + Compiler.InterfaceName(ViewId) +
                    " int(YukariPointStates[64].z)\n");
                Trace("View index stage=%u", Stage.stage);
            }
            if (Early)
            {
                // Without discard, coverage changes or external writes,
                // early testing is equivalent to fixed raster depth. Keep
                // the shader's private FragDepth for any subsequent reads.
                if (Raw || Mask.Id() || Pipeline.AlphaToCoverage ||
                    Source.find("discard") != std::string::npos ||
                    Source.find("SV_Coverage") != std::string::npos)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                auto Fields = ReplaceAccess(Source,
                    "    float gl_FragDepth : SV_Depth;\n", "");
                if (ReplaceAccess(Source,
                    "    stage_output.gl_FragDepth = gl_FragDepth;\n", "") !=
                        Fields || Source.find(" : SV_Depth") !=
                            std::string::npos)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Trace("Fixed early depth exports removed=%u", Fields);
            }
            if (Mask.Input())
            {
                if (Pipeline.Discard || Raw ||
                    !Mask.Read(Source, Pipeline.RasterSamples))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Pipeline.CoverageInput = true;
            }
            else if (Mask.Id())
            {
                if (Pipeline.SeparateAlpha || !Mask.Apply(Source))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Pipeline.Coverage = true;
                Trace("SM4 sample coverage lowered");
            }
            if (!Vertex && Legacy && (!Coverage::Index(Source,
                    Pipeline.Coverage) ||
                (Pipeline.Coverage && (Pipeline.SeparateAlpha ||
                    Pipeline.CoverageInput))))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (Vertex && Raw == 1 &&
                !LowerVertexStores(Source, Buffers[0], Pipeline))
            {
                Trace("Unsupported vertex storage write");
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (!Vertex && Raw == 1 &&
                Source.find("YukariBinding0.InterlockedAdd(") !=
                    std::string::npos)
            {
                if (!RelaxedFragmentAdd(Module->Words(), Module->WordCount))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                auto Status = LowerFragmentCounter(Layout.Device, Cache,
                    Buffers[0], Pipeline, Source);
                if (Status != VK_SUCCESS)
                {
                    return Status;
                }
            }
            else if (!Vertex && (Raw == 1 || ImageOutput.Image))
            {
                auto Status = LowerFragmentStore(Layout.Device, Cache,
                    ImageOutput.Image ? ImageOutput : Buffers[0], Pipeline,
                    Source, ImageFormat);
                if (Status != VK_SUCCESS)
                {
                    return Status;
                }
            }
            if (Raw && !LowerBufferAccess(Source, Buffers, Raw, Pipeline,
                false, true))
            {
                Trace("Unsupported graphics storage access");
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (Vertex)
            {
                Pipeline.VertexBase = Compiler.is_hlsl_aux_buffer_binding_used(
                    Base);
                Pipeline.SplitInstances = Pipeline.VertexBase &&
                    !Compiler.has_active_builtin(spv::BuiltInBaseInstance,
                        spv::StorageClassInput) &&
                    InstanceInput(Source, Pipeline.AttributeMask,
                        Native.Options.VertexInputs());
                if (!ViewportTransform(Source, Pipeline))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
            }
            MakeTailExplicit(Source);
            if (!Vertex)
            {
                FragmentLoops::Gradients(Source);
            }
            // An enclosing loop can be continued through a switch in
            // either graphics stage, but HLSL rejects the direct jump.
            FragmentLoops::Lower(Source, Vertex || Early || Raw ?
                nullptr : &Pipeline.ViewTable);
            FragmentLoops::ScalarRegion().Lower(Source);
            for (uint32_t N = 0; !Vertex && N < Pipeline.SampleCount; ++N)
            {
                if (Pipeline.ArrayLength[N] && !LowerPixelArray(Source, N,
                    Pipeline.ArrayBase[N], Pipeline.ArrayLength[N]))
                {
                    Trace("Unsupported pixel array access slot=%u", N);
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
            }
            if ((Pipeline.SampleCount || Pipeline.ViewTable) &&
                !ViewMapping::Apply(Source, Pipeline, false, !Vertex && Legacy))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (Vertex && Legacy && !Coverage::Loads(Source, &Pipeline))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (!Vertex && Pipeline.SeparateAlpha && !AddBlendAlpha(Source))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            // Coarse derivatives may use one adjacent pair for the quad.
            // Do not substitute this for an explicitly fine derivative.
            if (!Vertex && Options.shader_model < 50)
            {
                ReplaceAccess(Source, "ddx_coarse(", "ddx(");
                ReplaceAccess(Source, "ddy_coarse(", "ddy(");
            }
            ExtendArithmetic(Source);
            ScaleBinary(Source);
            if (Vertex && Pipeline.VertexWords)
            {
                auto Result = CompileVertexStores(Native, Cache, Pipeline,
                    Source, Stages.Stores);
                if (Result != VK_SUCCESS)
                {
                    return Result;
                }
            }
            if (Vertex && (!Pipeline.Discard || Pipeline.VertexWords) &&
                !RasterPosition(Source))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (Lines)
            {
                if (Vertex)
                {
                    auto Status = CompileLineRasterizer(Native, Cache,
                        Pipeline, Source, Stages);
                    if (Status != VK_SUCCESS)
                    {
                        return Status;
                    }
                }
                else
                {
                    Stages.PrimitiveId = Source.find(" : SV_PrimitiveID") !=
                        std::string::npos;
                    Stages.FragmentPosition = Source.find(" : SV_Position") !=
                        std::string::npos;
                }
            }
            auto Result = CompileCached(Native, Cache, Pipeline.CachedOnly,
                Stage.stage, Source.data(), Source.size(), Code);
            if (!Vertex && Result == VK_ERROR_FEATURE_NOT_PRESENT &&
                ViewMapping::SingleLevel(Source, Pipeline))
            {
                Result = CompileCached(Native, Cache, Pipeline.CachedOnly,
                    Stage.stage, Source.data(), Source.size(), Code);
            }
            return Result;
        }
        catch (std::bad_alloc const&)
        {
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        catch (std::exception const& Error)
        {
            Trace("Graphics SPIR-V rejected: %s", Error.what());
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
    }
}

namespace
{
    // Optional input evidence, before any specialization or translation.
    // Never replace an earlier capture, or affect the Vulkan result.
    void CaptureModule(
        VkShaderModuleCreateInfo const& Info,
        VkShaderModule_T& Module)
    {
        wchar_t Folder[1024] = {};
        wchar_t Debug[2] = {};
        if (::GetEnvironmentVariableW(L"YUKARI_DEBUG", Debug, 2) != 1 ||
            Debug[0] != L'1')
        {
            return;
        }
        DWORD Size = ::GetEnvironmentVariableW(L"YUKARI_TRACE_DIRECTORY",
            Folder, ARRAYSIZE(Folder));
        if (!Size || Size >= ARRAYSIZE(Folder) || Info.codeSize > 64u * 1024 * 1024)
        {
            return;
        }
        static std::atomic<uint32_t> Serial = 0;
        uint32_t Index = Serial++;
        wchar_t Path[1100] = {};
        if (::swprintf_s(Path, L"%ls\\Shader%06u.spv", Folder, Index) < 0)
        {
            return;
        }
        HANDLE File = ::CreateFileW(Path, GENERIC_WRITE, 0, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (File == INVALID_HANDLE_VALUE)
        {
            Yukari::Trace("Shader capture open failed: %lu", ::GetLastError());
            return;
        }
        DWORD Written = 0;
        BOOL Saved = ::WriteFile(File, Info.pCode,
            static_cast<DWORD>(Info.codeSize), &Written, nullptr);
        ::CloseHandle(File);
        bool Complete = Saved && Written == Info.codeSize;
        if (Complete)
        {
            Module.CaptureIndex = Index;
        }
        Yukari::Trace("Shader capture index=%u bytes=%lu complete=%u", Index,
            Written, Complete ? 1u : 0u);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateShaderModule(
    VkDevice device,
    VkShaderModuleCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkShaderModule* pShaderModule)
{
    UNREFERENCED_PARAMETER(device);
    *pShaderModule = VK_NULL_HANDLE;
    size_t Bytes = pCreateInfo->codeSize;
    if (pCreateInfo->pCode && Bytes >= 5 * sizeof(uint32_t))
    {
        Yukari::Trace("SPIR-V module version=0x%08X bytes=%zu",
            pCreateInfo->pCode[1], Bytes);
    }
    if (pCreateInfo->flags || Bytes < 5 * sizeof(uint32_t) ||
        Bytes % sizeof(uint32_t) || !pCreateInfo->pCode ||
        pCreateInfo->pCode[0] != spv::MagicNumber)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    if (!VkShaderModule_T::CheckModule(
        pCreateInfo->pCode,
        Bytes / sizeof(uint32_t)))
    {
        Yukari::Trace("SPIR-V translation rejected: module format or model");
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    VkShaderModule_T* Module = Yukari::Allocate<VkShaderModule_T>(
        pAllocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT,
        Bytes);
    if (!Module)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Module->WordCount = Bytes / sizeof(uint32_t);
    ::memcpy(Module->Words(), pCreateInfo->pCode, Bytes);
    ::CaptureModule(*pCreateInfo, *Module);
    *pShaderModule = Yukari::ToHandle<VkShaderModule>(Module);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyShaderModule(
    VkDevice device,
    VkShaderModule shaderModule,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(
        Yukari::FromHandle<VkShaderModule_T>(shaderModule),
        pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineLayout(
    VkDevice device,
    VkPipelineLayoutCreateInfo const* pCreateInfo,
    VkAllocationCallbacks const* pAllocator,
    VkPipelineLayout* pPipelineLayout)
{
    *pPipelineLayout = VK_NULL_HANDLE;
    if (pCreateInfo->flags || pCreateInfo->setLayoutCount > Yukari::SetCount)
    {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    VkShaderStageFlags Stages = 0;
    for (uint32_t N = 0; N < pCreateInfo->pushConstantRangeCount; ++N)
    {
        auto const& Range = pCreateInfo->pPushConstantRanges[N];
        if (!Range.size || !Range.stageFlags || (Stages & Range.stageFlags) ||
            (Range.offset | Range.size) % 4 ||
            Range.offset >= Yukari::PushBytes ||
            Range.size > Yukari::PushBytes - Range.offset)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        Stages |= Range.stageFlags;
    }
    auto Layout = Yukari::Allocate<VkPipelineLayout_T>(pAllocator);
    if (!Layout)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    Layout->Device = device;
    Layout->PushStages = Stages;
    for (uint32_t N = 0; N < pCreateInfo->pushConstantRangeCount; ++N)
    {
        auto const& Range = pCreateInfo->pPushConstantRanges[N];
        for (uint32_t Byte = Range.offset; Byte < Range.offset + Range.size;
            Byte += 4)
        {
            Layout->Visibility[Byte / 4] |= Range.stageFlags;
        }
    }
    for (uint32_t N = 0; N < pCreateInfo->setLayoutCount; ++N)
    {
        Layout->Sets[N] = *Yukari::FromHandle<VkDescriptorSetLayout_T>(
            pCreateInfo->pSetLayouts[N]);
    }
    *pPipelineLayout = Yukari::ToHandle<VkPipelineLayout>(Layout);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyPipelineLayout(
    VkDevice device,
    VkPipelineLayout pipelineLayout,
    VkAllocationCallbacks const* pAllocator)
{
    UNREFERENCED_PARAMETER(device);
    Yukari::Free(
        Yukari::FromHandle<VkPipelineLayout_T>(pipelineLayout),
        pAllocator);
}

// A translation owns only source and pre-compilation metadata. The current
// pipeline still needs its own cache lookup, reflection and native objects.
struct Yukari::ComputeTranslation
{
    static constexpr size_t Budget = 64 * 1024;
    std::vector<uint32_t> Module;
    std::string Entry;
    std::string Source;
    VkPipeline_T Program;

    struct Inputs
    {
        uint32_t Count = 0;
        ResourceSlot Slots[BindingCount];
        uint32_t Constants = 0;
        uint32_t Ids[32] = {};
        uint32_t Bits[32] = {};

        bool Set(
            VkSpecializationInfo const& Info,
            ResourceSlot const* Resources,
            uint32_t Buffers)
        {
            if (!Info.mapEntryCount ||
                Info.mapEntryCount > ARRAYSIZE(this->Ids))
            {
                return false;
            }
            this->Count = Buffers;
            std::copy_n(Resources, Buffers, this->Slots);
            this->Constants = Info.mapEntryCount;
            auto Data = static_cast<uint8_t const*>(Info.pData);
            for (uint32_t I = 0; I < this->Constants; ++I)
            {
                auto const& Item = Info.pMapEntries[I];
                if (!Data ||
                    Item.size != sizeof(uint32_t) ||
                    Item.offset > Info.dataSize ||
                    Item.size > Info.dataSize - Item.offset)
                {
                    return false;
                }
                this->Ids[I] = Item.constantID;
                ::memcpy(&this->Bits[I], Data + Item.offset, Item.size);
            }
            return true;
        }

        bool Matches(Inputs const& Other) const
        {
            auto Bytes = this->Constants * sizeof(uint32_t);
            if (this->Count != Other.Count ||
                this->Constants != Other.Constants ||
                ::memcmp(this->Ids, Other.Ids, Bytes) ||
                ::memcmp(this->Bits, Other.Bits, Bytes))
            {
                return false;
            }
            for (uint32_t I = 0; I < this->Count; ++I)
            {
                auto const& A = this->Slots[I];
                auto const& B = Other.Slots[I];
                if (A.Set != B.Set ||
                    A.Binding != B.Binding ||
                    A.Element != B.Element ||
                    A.Half != B.Half)
                {
                    return false;
                }
            }
            return true;
        }
    };
    Inputs Key;
};

namespace
{
    // Cross defines callees before their callers. Thread the GS stream
    // through storage-writing helpers, including transitive calls. A
    // stream cannot be a global or a value copied into a function.
    bool PassStream(std::string& Source)
    {
        namespace Phases = Yukari::GroupPhases;
        size_t Start = 0;
        for (;;)
        {
            auto Open = Source.find(")\n{\n", Start);
            auto Entry = Source.find("void comp_main()", Start);
            if (Entry == std::string::npos || Open >= Entry)
            {
                return Entry != std::string::npos;
            }
            auto End = Phases::Close(Source, Open + 2);
            if (End == std::string::npos)
            {
                return false;
            }
            Start = End + 1;
            auto Body = Source.substr(Open, End - Open);
            if (!Phases::WritesOutput(Body) &&
                Body.find("(Stream") == std::string::npos)
            {
                continue;
            }
            auto Params = Source.rfind('(', Open);
            auto Space = Source.rfind(' ', Params);
            if (Params >= Open || Space >= Params)
            {
                return false;
            }
            auto Name = Source.substr(Space + 1, Params - Space - 1);
            if (!Phases::Identifier(Name))
            {
                return false;
            }
            std::string Param = "inout PointStream<YukariPoint> Stream";
            if (Params + 1 != Open)
            {
                Param += ", ";
            }
            Source.insert(Params + 1, Param);
            Start += Param.size();
            size_t Call = Start;
            while ((Call = Phases::FindName(Source, Name, Call)) !=
                std::string::npos)
            {
                Call += Name.size();
                if (Source[Call] == '(')
                {
                    ++Call;
                    Source.insert(Call, Source[Call] == ')' ?
                        "Stream" : "Stream, ");
                }
            }
            Yukari::Trace("SM4 geometry stream parameter forwarded");
        }
    }

    // Count the scalar points produced by LowerWrites, not buffer bytes.
    // Count both sides of every selection. A helper can be called many
    // times, and a store on a back edge needs the continuation protocol.
    uint32_t CountPoints(
        std::string const& Source,
        uint32_t Lanes)
    {
        auto Main = Source.find("void comp_main()");
        if (Main == std::string::npos ||
            Source.find("PointStream<") != std::string::npos ||
            Source.find("YukariCheckpoint(") != std::string::npos ||
            Source.find("YukariRejectJournal(") != std::string::npos)
        {
            return 0;
        }
        // The output signature contains a position and one scalar value.
        constexpr uint32_t Limit = 1024 / 5;
        uint32_t Total = 0;
        for (auto Name : { "YukariLane(", "YukariHalfLane(",
            "YukariOutput.Store" })
        {
            auto Start = Source.find(Name);
            if (Start == std::string::npos)
            {
                continue;
            }
            if (Start < Main ||
                Yukari::GroupPhases::RepeatedStore(Source, Name))
            {
                return 0;
            }
            auto Length = ::strlen(Name);
            bool Store = !::strcmp(Name, "YukariOutput.Store");
            bool SplitHalf = Lanes != 2 && !::strcmp(Name, "YukariHalfLane(");
            while (Start != std::string::npos)
            {
                Start += Length;
                uint32_t Points = SplitHalf ? 2u : 1u;
                if (Store)
                {
                    Points = Lanes;
                    if (Source[Start] >= '2' && Source[Start] <= '4')
                    {
                        Points *= Source[Start++] - '0';
                    }
                    if (Source[Start] != '(')
                    {
                        return 0;
                    }
                }
                Total += Points;
                if (Total > Limit)
                {
                    return 0;
                }
                Start = Source.find(Name, Start);
            }
        }
        return Total;
    }

    // Cross normally consumes a complete cbuffer for NumWorkgroups. Move
    // its sole uint3 to the matching first three words of the dispatch grid.
    // b14 is only a translation marker and must not reach the SM4 compiler.
    bool MergeGroupCount(std::string& Source)
    {
        std::string Marker = " : register(b14)\n{\n    uint3 ";
        auto At = Source.find(Marker);
        auto Begin = Source.rfind("cbuffer ", At);
        auto End = Source.find(" : packoffset(c0);\n};", At);
        if (At == std::string::npos || Begin >= At ||
            End == std::string::npos || End <= At + Marker.size())
        {
            return false;
        }
        auto Alias = Source.substr(At + Marker.size(), End - At -
            Marker.size());
        if (!Yukari::GroupPhases::Identifier(Alias))
        {
            return false;
        }
        Source.replace(Begin, Source.find("};", End) + 2 - Begin,
            "#define " + Alias + " YukariCounts\n");
        return true;
    }

    VkFormat StorageFormat(spv::ImageFormat Format)
    {
        switch (Format)
        {
        case spv::ImageFormatRgba32ui:
            return VK_FORMAT_R32G32B32A32_UINT;
        case spv::ImageFormatRgba32i:
            return VK_FORMAT_R32G32B32A32_SINT;
        case spv::ImageFormatRgba32f:
            return VK_FORMAT_R32G32B32A32_SFLOAT;
        case spv::ImageFormatRg32ui:
            return VK_FORMAT_R32G32_UINT;
        case spv::ImageFormatRg32i:
            return VK_FORMAT_R32G32_SINT;
        case spv::ImageFormatRg32f:
            return VK_FORMAT_R32G32_SFLOAT;
        case spv::ImageFormatR32ui:
            return VK_FORMAT_R32_UINT;
        case spv::ImageFormatR32i:
            return VK_FORMAT_R32_SINT;
        case spv::ImageFormatR32f:
            return VK_FORMAT_R32_SFLOAT;
        case spv::ImageFormatRgba16f:
            return VK_FORMAT_R16G16B16A16_SFLOAT;
        case spv::ImageFormatRgba8Snorm:
            return VK_FORMAT_R8G8B8A8_SNORM;
        case spv::ImageFormatRgba16ui:
            return VK_FORMAT_R16G16B16A16_UINT;
        case spv::ImageFormatRgba16i:
            return VK_FORMAT_R16G16B16A16_SINT;
        case spv::ImageFormatRgba8ui:
            return VK_FORMAT_R8G8B8A8_UINT;
        case spv::ImageFormatRgba8i:
            return VK_FORMAT_R8G8B8A8_SINT;
        case spv::ImageFormatRgba8:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case spv::ImageFormatRgb10A2:
            return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        case spv::ImageFormatRgb10a2ui:
            return VK_FORMAT_A2B10G10R10_UINT_PACK32;
        default:
            return VK_FORMAT_UNDEFINED;
        }
    }

    VkImageViewType ViewType(spv::Dim Dimension, bool Array)
    {
        switch (Dimension)
        {
        case spv::Dim1D:
            return Array ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
        case spv::Dim2D:
            return Array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        case spv::Dim3D:
            return VK_IMAGE_VIEW_TYPE_3D;
        case spv::DimCube:
            return Array ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY :
                VK_IMAGE_VIEW_TYPE_CUBE;
        default:
            return VK_IMAGE_VIEW_TYPE_MAX_ENUM;
        }
    }

    // t0..t23 are immutable raw snapshots. Sampled textures and typed
    // texel buffers start above them, with an independent s-register map
    // so one image may be paired with several separate sampler objects.
    bool MapTextures(spirv_cross::CompilerHLSL& Compiler,
        spirv_cross::ShaderResources const& Resources,
        Yukari::BufferArrays const& Arrays, VkPipelineLayout_T const& Layout,
        VkPipeline_T& Pipeline)
    {
        for (auto List : { &Resources.sampled_images,
            &Resources.separate_images, &Resources.separate_samplers })
        {
            for (auto const& Resource : *List)
            {
                Yukari::ResourceSlot Source;
                spirv_cross::HLSLResourceBinding Map = {};
                auto const& Type = Compiler.get_type(Resource.type_id);
                if (!Arrays.Locate(Compiler, Resource.id, Layout, Source,
                    Map) || !Type.array.empty())
                {
                    return false;
                }
                auto const& Binding = Layout.Sets[Source.Set].Bindings[
                    Source.Binding];
                bool State = List == &Resources.separate_samplers;
                bool Buffer = !State && Type.image.dim == spv::DimBuffer;
                auto Expected = State ? VK_DESCRIPTOR_TYPE_SAMPLER : Buffer ?
                    VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : List ==
                    &Resources.sampled_images ?
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
                    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                if (!::MapDescriptor(Compiler, Resource.id,
                    Binding.descriptorType, Expected, Map) ||
                    !(Binding.stageFlags & VK_SHADER_STAGE_COMPUTE_BIT))
                {
                    return false;
                }
                Map.stage = spv::ExecutionModelGLCompute;
                if (!State)
                {
                    auto Slot = Pipeline.SampleCount;
                    auto View = ::ViewType(Type.image.dim, Type.image.arrayed);
                    if (Slot >= Yukari::SamplerSlots ||
                        (View == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY &&
                            !Layout.Device->CubeArrays) ||
                        (!Buffer && View == VK_IMAGE_VIEW_TYPE_MAX_ENUM))
                    {
                        return false;
                    }
                    Pipeline.Dimensions[Slot] = View;
                    if (Type.image.ms)
                    {
                        Pipeline.Multisampled |= 1u << Slot;
                    }
                    Pipeline.Samples[Pipeline.SampleCount++] = Source;
                    Map.srv.register_binding = Yukari::FirstTexture + Slot;
                }
                if (State || Expected ==
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
                {
                    if (Pipeline.SamplerCount >= Yukari::SamplerSlots)
                    {
                        return false;
                    }
                    Map.sampler.register_binding = Pipeline.SamplerCount;
                    Pipeline.Samplers[Pipeline.SamplerCount++] = Source;
                }
                Compiler.add_hlsl_resource_binding(Map);
            }
        }
        return true;
    }

    // Cross uses one-trip loops for structured exits. Mark only a literal
    // false continuation, after any suspension points have been lowered.
    // Otherwise FXC can require an X3557 retry for every nested selection.
    void UnrollSinglePassLoops(std::string& Source)
    {
        size_t At = 0;
        while ((At = Source.find("do\n", At)) != std::string::npos)
        {
            auto Line = Source.rfind('\n', At) + 1;
            auto Open = Source.find_first_not_of(" \t\n", At + 3);
            auto End = Yukari::GroupPhases::Close(Source, Open);
            if (End != std::string::npos &&
                Source.find_first_not_of(" \t", Line) == At &&
                (!Source.compare(End, 15, "} while(false);") ||
                    !Source.compare(End, 16, "} while (false);")))
            {
                Source.insert(At, "[unroll] ");
                At += 9;
            }
            At += 3;
        }
    }

    VkResult CompilePipeline(
        VkDevice Device,
        VkPipelineCache Cache,
        VkComputePipelineCreateInfo const& Info,
        VkPipeline_T& Pipeline,
        bool TryPhases = false,
        bool Native = false)
    {
        VkPipelineShaderStageCreateInfo const& Stage = Info.stage;
        auto Layout = Yukari::FromHandle<VkPipelineLayout_T>(Info.layout);
        if ((Info.flags & Yukari::ControlFlags) && !Device->CacheControl)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        bool CachedOnly = (Info.flags &
            VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) != 0;
        if (!Layout || Layout->Device != Device ||
            Stage.flags || Stage.stage != VK_SHADER_STAGE_COMPUTE_BIT ||
            !Stage.module || !Stage.pName)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        auto Module = Yukari::FromHandle<VkShaderModule_T>(Stage.module);
        Pipeline.DispatchBase =
            (Info.flags & VK_PIPELINE_CREATE_DISPATCH_BASE_BIT) != 0;
        Pipeline.CaptureIndex = Module->CaptureIndex;
        Pipeline.InvocationLimit = Device->Native.Options.GroupSize();
        Yukari::ComputeMode Mode = Device->Native.Compute;
        if (Mode == Yukari::ComputeMode::Unavailable)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        try
        {
            Yukari::BufferArrays Arrays;
            uint32_t HalfBlock = 0;
            auto Words = Yukari::LowerShader(
                Module->Words(),
                Module->WordCount,
                Stage,
                Arrays,
                Device->Storage16,
                HalfBlock);
            bool LocalCalls = false;
            if (Words.empty())
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            Yukari::CollapseSwitches(Words);
            bool Subgroups = false;
            if (!Yukari::SubgroupInputs(Words, Stage, Pipeline, Subgroups))
            {
                Yukari::Trace("Unsupported subgroup interface");
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (!TryPhases)
            {
                Yukari::ComputeSelections().Lower(Words,
                    Stage.pSpecializationInfo, Subgroups);
            }
            if (!Yukari::SelectComputeEntry(Words, Stage.pName) ||
                !Yukari::ComputeCalls(Words).Lower(Words, LocalCalls))
            {
                Yukari::Trace("Unsupported compute call graph");
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            Yukari::AtomicOrder Order;
            if (!Order.Prepare(Words, LocalCalls, Subgroups, TryPhases,
                Native))
            {
                if (!TryPhases && !Native)
                {
                    Yukari::Trace("Unsupported atomic operation or semantics");
                }
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (!Yukari::LowerComponents(Words))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (!Yukari::BlockCopies().Lower(Words))
            {
                Yukari::Trace("Unsupported composite storage copy");
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (Pipeline.Paired &&
                (!Order.Eligible ||
                    !Order.BufferFence ||
                    Order.Loop ||
                    Order.Private ||
                    LocalCalls ||
                    Subgroups))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            bool Packed = false;
            bool Fenced = Order.BufferFence && Order.Barriers &&
                !Order.Shared && !Order.Storage && !Order.Images && !Subgroups;
            if (Order.Workgroup &&
                !Pipeline.Paired &&
                !Pipeline.IndependentTile &&
                (!Native || Fenced))
            {
                spirv_cross::CompilerHLSL Original(Words);
                Original.set_entry_point(Stage.pName,
                    spv::ExecutionModelGLCompute);
                if (!Yukari::SpecializeCompute(Original,
                    Stage.pSpecializationInfo, Pipeline, false))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                if (!Native &&
                    !TryPhases &&
                    !Subgroups &&
                    Yukari::GroupPhases::TileRows::Candidate(
                        Original,
                        Words,
                        Order))
                {
                    VkPipeline_T Trial;
                    Trial.IndependentTile = true;
                    auto Status = ::CompilePipeline(Device, Cache, Info, Trial);
                    if (Status == VK_SUCCESS)
                    {
                        Pipeline = std::move(Trial);
                        return Status;
                    }
                    if (Status != VK_ERROR_FEATURE_NOT_PRESENT &&
                        Status != VK_PIPELINE_COMPILE_REQUIRED)
                    {
                        return Status;
                    }
                }
                bool Single = Pipeline.LocalSizeX == 1 &&
                    Pipeline.LocalSizeY == 1 && Pipeline.LocalSizeZ == 1;
                if ((!Native || Single) &&
                    !Yukari::GroupPhases::WorkgroupMemory(Original).Pack(
                        Words, !Native && (Order.Shared || Order.Loop ||
                            !Order.Eligible), Packed, Pipeline,
                        Subgroups && Order.Barriers && Order.Eligible &&
                            !Order.Storage && !Order.Images && !Order.Shared &&
                            !Order.BufferFence, Native))
                {
                    Yukari::Trace("Unsupported workgroup memory layout");
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
            }
            // Unlike sampling, storage cube accesses use integer (x,y,face)
            // coordinates. Cross has no RWTextureCube. Present a 2D array to
            // its emitter and keep the original type for descriptor checks.
            std::unordered_map<uint32_t, VkImageViewType> Cubes;
            for (size_t I = 5; I < Words.size(); I += Words[I] >> 16)
            {
                auto Code = Words.data() + I;
                // Unroll is a hint in SPIR-V, but a hard requirement for
                // FXC. A loop containing a rendezvous can have a dynamic
                // trip count and can be split across several lane sweeps.
                if (Order.Barriers &&
                    (Code[0] & 0xffff) == spv::OpLoopMerge &&
                    (Code[0] >> 16) >= 4)
                {
                    Code[3] &= ~spv::LoopControlUnrollMask;
                }
                if ((Code[0] & 0xffff) == spv::OpTypeImage &&
                    Code[0] >> 16 >= 9 && Code[3] == spv::DimCube &&
                    Code[7] == 2)
                {
                    if (Code[5] && !Device->CubeArrays)
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    Cubes[Code[1]] = Code[5] ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY :
                        VK_IMAGE_VIEW_TYPE_CUBE;
                    Code[3] = spv::Dim2D;
                    Code[5] = 1;
                }
            }
            if (!Arrays.Split(Words, true))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            Yukari::BFloatStorage Narrow;
            if (!Narrow.Lower(Words))
            {
                Yukari::Trace("Unsupported bfloat16 storage operation");
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            // Naming, liveness and specialization must use the same IDs
            // as Cross, after entry selection and pointer lowering.
            Yukari::ShadowOperands Shadows;
            if (!Shadows.Capture(Words))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            Yukari::SubgroupCompiler Compiler(Words);
            Shadows.Pin(Compiler);
            Compiler.Program.Ordered = Subgroups;
            Compiler.Program.Parallel = Pipeline.CheckpointWords != 0;
            Arrays.Decorate(Compiler);
            Compiler.set_entry_point(
                Stage.pName,
                spv::ExecutionModelGLCompute);
            auto Active = Compiler.ActiveVariables(Module->Words()[3]);
            auto Resources = Compiler.get_shader_resources(Active);
            bool Cooperative = Order.Workgroup || Order.Barriers ||
                Order.Storage || Order.BufferFence;
            if (Native && !Resources.storage_images.empty() && Cooperative)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            // Ordinary independent programs need no second translation.
            Native &= Cooperative || (Resources.storage_images.empty() &&
                Resources.storage_buffers.size() > 1);
            auto Groups = Compiler.remap_num_workgroups_builtin();
            if (Groups)
            {
                Pipeline.GroupCount = true;
                // Neither sparse API binding numbers nor the private
                // descriptor-array set may remap the group-count cbuffer.
                Compiler.set_decoration(Groups, spv::DecorationDescriptorSet,
                    Yukari::SetCount + 1);
                Compiler.set_decoration(Groups, spv::DecorationBinding, 14);
                Active.insert(Groups);
            }
            Compiler.set_enabled_interface_variables(Active);
            if (Resources.uniform_buffers.size() > Yukari::ComputeUniforms ||
                !::MapTextures(Compiler, Resources, Arrays, *Layout,
                    Pipeline) ||
                Resources.push_constant_buffers.size() > 1 ||
                Resources.storage_buffers.size() > Yukari::BindingCount ||
                Resources.storage_images.size() > Yukari::StorageImages ||
                !Yukari::SpecializeCompute(Compiler,
                    Stage.pSpecializationInfo, Pipeline))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            for (auto const& Block : Resources.uniform_buffers)
            {
                auto& Slot = Pipeline.Uniforms[Pipeline.UniformCount];
                spirv_cross::HLSLResourceBinding Map = {};
                if (!Arrays.Locate(Compiler, Block.id, *Layout, Slot, Map) ||
                    !Compiler.get_type(Block.type_id).array.empty() ||
                    Compiler.get_declared_struct_size(
                        Compiler.get_type(Block.base_type_id)) > 65536)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                auto const& InfoSlot = Layout->Sets[Slot.Set].Bindings[
                    Slot.Binding];
                if (Yukari::BufferType(InfoSlot.descriptorType) !=
                    VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
                    !(InfoSlot.stageFlags & VK_SHADER_STAGE_COMPUTE_BIT))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Map.stage = spv::ExecutionModelGLCompute;
                Map.cbv.register_binding = Yukari::FirstUniform +
                    Pipeline.UniformCount++;
                if (!Compiler.MapUniform(Block, Map))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Compiler.add_hlsl_resource_binding(Map);
            }
            for (auto const& Block : Resources.push_constant_buffers)
            {
                auto const& Type = Compiler.get_type(Block.base_type_id);
                if (!(Layout->PushStages & VK_SHADER_STAGE_COMPUTE_BIT) ||
                    Compiler.get_declared_struct_size(Type) > Yukari::PushBytes)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Pipeline.ComputePush = true;
                spirv_cross::HLSLResourceBinding Push = {};
                Push.stage = spv::ExecutionModelGLCompute;
                Push.desc_set =
                    spirv_cross::ResourceBindingPushConstantDescriptorSet;
                Push.binding = spirv_cross::ResourceBindingPushConstantBinding;
                Push.cbv.register_binding = Yukari::PushSlot;
                Compiler.add_hlsl_resource_binding(Push);
            }
            bool QuerySize = false;
            for (size_t I = 5; I < Words.size(); I += Words[I] >> 16)
            {
                QuerySize |= (Words[I] & 0xffff) == spv::OpImageQuerySize;
            }
            auto& List = Resources.storage_buffers;
            uint32_t Buffers = static_cast<uint32_t>(List.size());
            for (auto const& Image : Resources.storage_images)
            {
                auto const& Type = Compiler.get_type(Image.type_id).image;
                auto Format = ::StorageFormat(Type.format);
                bool Direct = !Buffers && !Order.Required && !QuerySize &&
                    !Type.arrayed &&
                    Resources.storage_images.size() == 1 &&
                    Compiler.has_decoration(Image.id,
                        spv::DecorationNonReadable) &&
                    (Type.format == spv::ImageFormatR32f ||
                        (Type.format == spv::ImageFormatRgba8 &&
                            Type.dim == spv::Dim2D));
                if (!Direct && Format != VK_FORMAT_UNDEFINED &&
                    (Type.dim == spv::Dim1D || Type.dim == spv::Dim2D ||
                        Type.dim == spv::Dim3D || Type.dim == spv::DimBuffer) &&
                    !Type.ms)
                {
                    auto Index = Pipeline.WordImages++;
                    auto Cube = Cubes.find(Image.base_type_id);
                    Pipeline.ImageTypes[Index] = Cube == Cubes.end() ?
                        ::ViewType(Type.dim, Type.arrayed) : Cube->second;
                    Pipeline.ImageFormats[Index] = Format;
                }
                else
                {
                    if (Buffers || Resources.storage_images.size() != 1)
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    Pipeline.ImageOutput = true;
                    Pipeline.Storage = true;
                }
                List.push_back(Image);
            }
            if (Order.Images && !Pipeline.WordImages)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            Yukari::ResourceSlot Slots[Yukari::StorageSlots];
            uint32_t Count = 0;
            for (auto const& Resource : List)
            {
                if (Count >= Yukari::StorageSlots)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                bool Image = Count >= Buffers;
                auto& Output = Pipeline.ImageOutput ? Pipeline.Output :
                    Slots[Count];
                spirv_cross::HLSLResourceBinding Map = {};
                auto const& Type = Compiler.get_type(Resource.type_id);
                if (!Arrays.Locate(Compiler, Resource.id, *Layout, Output,
                    Map) || !Type.array.empty())
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                auto const& Binding =
                    Layout->Sets[Output.Set].Bindings[Output.Binding];
                auto Expected = Image && Type.image.dim == spv::DimBuffer ?
                    VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER :
                    Image ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
                    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                if (Yukari::BufferType(Binding.descriptorType) != Expected ||
                    !(Binding.stageFlags & VK_SHADER_STAGE_COMPUTE_BIT))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                if (Image && Pipeline.WordImages)
                {
                    Output.Image = Count - Buffers + 1;
                    Pipeline.BufferInfo = true;
                }
                if (Pipeline.ImageOutput)
                {
                    Pipeline.TexelOutput = Type.image.dim == spv::DimBuffer;
                    Pipeline.VolumeOutput = Type.image.dim == spv::Dim3D;
                    Pipeline.RowOutput = Type.image.dim == spv::Dim1D;
                    Pipeline.PackedColorOutput =
                        Type.image.format == spv::ImageFormatRgba8 &&
                        Type.image.dim == spv::Dim2D;
                    if ((!Pipeline.PackedColorOutput &&
                        Type.image.format != spv::ImageFormatR32f) ||
                        Type.image.ms || Type.image.arrayed ||
                        (!Pipeline.VolumeOutput && !Pipeline.TexelOutput &&
                            !Pipeline.RowOutput &&
                            Type.image.dim != spv::Dim2D))
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                }
                Compiler.set_name(Resource.id, Pipeline.ImageOutput ?
                    "YukariOutput" : "YukariBinding" + std::to_string(Count));
                // Distinct block types may view the same SSBO (for example
                // scalar and vec4 arrays). Cross maps by set and binding,
                // so give each declaration its own translation-only key.
                if (!Image)
                {
                    Output.Half = Resource.base_type_id == HalfBlock;
                    if (!Narrow.Map(Compiler, Resource.base_type_id, Output))
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    Map.desc_set = Yukari::SetCount + 2;
                    Map.binding = Count;
                    Compiler.set_decoration(Resource.id,
                        spv::DecorationDescriptorSet, Map.desc_set);
                    Compiler.set_decoration(Resource.id,
                        spv::DecorationBinding, Map.binding);
                }
                Map.stage = spv::ExecutionModelGLCompute;
                Map.uav.register_binding = Pipeline.ImageOutput ? 0 : Count++;
                Compiler.add_hlsl_resource_binding(Map);
            }
            Narrow.IndexArrays(Compiler);
            Compiler.update_active_builtins();
            Pipeline.GlobalId = Compiler.has_active_builtin(
                spv::BuiltInGlobalInvocationId,
                spv::StorageClassInput);
            Pipeline.GroupId = Compiler.has_active_builtin(
                spv::BuiltInWorkgroupId,
                spv::StorageClassInput);
            Pipeline.LocalId = Compiler.has_active_builtin(
                spv::BuiltInLocalInvocationId,
                spv::StorageClassInput);
            Pipeline.LocalIndex = Compiler.has_active_builtin(
                spv::BuiltInLocalInvocationIndex,
                spv::StorageClassInput);
            bool Renamed = Yukari::SeparateConstants(Compiler);
            bool Private = false;
            Compiler.Waves = (Pipeline.LocalSizeX * Pipeline.LocalSizeY *
                Pipeline.LocalSizeZ + Yukari::SubgroupWidth - 1) /
                Yukari::SubgroupWidth;
            bool Independent = !Subgroups &&
                VkShaderModule_T::HasIndependentInvocations(Words, Private);
            bool Point = Mode == Yukari::ComputeMode::IndependentVertices;
            Pipeline.CanStripe = Independent && !Point && !Private &&
                Pipeline.LocalSizeX * Pipeline.LocalSizeY *
                    Pipeline.LocalSizeZ > 128;
            // Compare resolved descriptor indices after validating this
            // layout and applying every specialization. Never reuse the
            // originating module handle, capture number or native cache.
            using Yukari::ComputeTranslation;
            ComputeTranslation::Inputs Key;
            constexpr size_t Limit = ComputeTranslation::Budget /
                sizeof(uint32_t);
            bool Reusable = Independent &&
                !Cooperative &&
                !Native &&
                !TryPhases &&
                !Pipeline.Paired &&
                !Pipeline.IndependentTile &&
                !Pipeline.SampleCount &&
                !Pipeline.SamplerCount &&
                !Pipeline.UniformCount &&
                Buffers &&
                Buffers == Count &&
                !Stage.pNext &&
                !Info.pNext &&
                !Info.flags &&
                Stage.pSpecializationInfo &&
                Module->WordCount <= Limit &&
                ::strnlen_s(Stage.pName, 257) <= 256 &&
                Key.Set(*Stage.pSpecializationInfo, Slots, Buffers);
            if (Reusable)
            {
                std::lock_guard<std::mutex> Lock(Device->ComputeMutex);
                for (auto const& Item : Device->Translations)
                {
                    if (Item &&
                        Item->Module.size() == Module->WordCount &&
                        Item->Entry == Stage.pName &&
                        Item->Key.Matches(Key) &&
                        !::memcmp(
                            Item->Module.data(),
                            Module->Words(),
                            Module->WordCount * sizeof(uint32_t)))
                    {
                        Pipeline = Item->Program;
                        Pipeline.CaptureIndex = Module->CaptureIndex;
                        Yukari::Trace("Compute translation reused");
                        return Yukari::CreateComputeShader(
                            { Device, Cache, CachedOnly },
                            Item->Source.data(),
                            Item->Source.size(),
                            Pipeline);
                    }
                }
            }
            bool Phases = !Native && !Subgroups && !Independent && !Packed &&
                Yukari::GroupPhases::Prepare(Compiler, Words.data(),
                    Words.size());
            std::vector<uint8_t> Comparisons;
            if (Stage.pSpecializationInfo)
            {
                Yukari::NameComparisons(Compiler, Words.data(),
                    Words.size(), Comparisons);
            }
            auto Common = Compiler.get_common_options();
            Common.force_zero_initialized_variables = true;
            Compiler.set_common_options(Common);
            auto Options = Compiler.get_hlsl_options();
            Options.shader_model = Device->Native.Options.ShaderModel();
            Options.force_storage_buffer_as_uav = true;
            Compiler.set_hlsl_options(Options);
            std::string Source;
            if (!Compiler.Translate(Resources, Pipeline, Source) ||
                !Shadows.Restore(Compiler, Source) ||
                (Pipeline.SampleCount &&
                    !Yukari::ViewMapping::Apply(Source, Pipeline, true)) ||
                (Options.shader_model == 40 && !Yukari::Coverage::Loads(
                    Source, &Pipeline, Yukari::FirstTexture)))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (Subgroups)
            {
                Compiler.Helpers(Source);
            }
            if (Pipeline.GroupCount && !::MergeGroupCount(Source))
            {
                Yukari::Trace("Unsupported group count declaration");
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            // Byte offsets already include each view's SPIR-V stride. Use
            // just one raw snapshot and journal tag per descriptor element.
            bool HasHalf = false;
            for (uint32_t I = 0; I < Buffers; ++I)
            {
                if (Slots[I].Half)
                {
                    HasHalf = true;
                    if (Native)
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    auto Name = "YukariBinding" + std::to_string(I) + ".";
                    bool Read = Source.find(Name + "Load") != std::string::npos;
                    bool Write = Source.find(Name + "Store") !=
                        std::string::npos;
                    if (Source.find(Name + "Interlocked") != std::string::npos)
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                    Yukari::Trace("SM4 half slot=%u read=%u write=%u", I,
                        Read ? 1u : 0u, Write ? 1u : 0u);
                }
                for (uint32_t K = 0; K < I; ++K)
                {
                    if (Slots[K].Set == Slots[I].Set &&
                        Slots[K].Binding == Slots[I].Binding &&
                        Slots[K].Element == Slots[I].Element)
                    {
                        auto View = "YukariBinding" + std::to_string(I) + ".";
                        auto Base = "YukariBinding" + std::to_string(K) + ".";
                        // An independent snapshot cannot forward stores to
                        // another view. Require the journal for mutation.
                        auto Writes = [&](std::string const& Name)
                        {
                            return Source.find(Name + "Store") !=
                                std::string::npos ||
                                Source.find(Name + "Interlocked") !=
                                    std::string::npos;
                        };
                        if (Slots[I].Half != Slots[K].Half &&
                            !Writes(View) && !Writes(Base))
                        {
                            continue;
                        }
                        if (Slots[I].Half != Slots[K].Half ||
                            (!Slots[I].Half && !Native && !Order.Storage &&
                                !Order.BufferFence &&
                                (Writes(View) || Writes(Base))))
                        {
                            return VK_ERROR_FEATURE_NOT_PRESENT;
                        }
                        Yukari::ReplaceAccess(Source, View, Base);
                        Yukari::Trace("SM4 storage view=%u canonical=%u", I, K);
                        break;
                    }
                }
            }
            if ((Pipeline.HalfPairs || (Subgroups &&
                Source.find("f32tof16(") != std::string::npos)) &&
                !Yukari::LowerHalfPack(Source))
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            Yukari::LowerHalfUnpack(Source);
            if (Stage.pSpecializationInfo)
            {
                Yukari::LowerIntegerCasts(Compiler, Source);
                // Keep any remaining subgroup branches structured. Late
                // folding leaves bare scopes around suspension points.
                if (!Subgroups)
                {
                    Yukari::FoldComparisons(Source, Comparisons);
                }
            }
            for (uint32_t N = 0; N < Pipeline.WordImages; ++N)
            {
                bool Query = false;
                if (!Yukari::LowerWordImage(Source, Buffers + N, N,
                    Pipeline.ImageFormats[N], Pipeline.ImageTypes[N],
                    Independent && !Order.Required && !Order.Loop, Query))
                {
                    Yukari::Trace("Unsupported word image access");
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                if (Query)
                {
                    Pipeline.Queries[N] = Slots[Buffers + N];
                }
            }
            if (Native && (Cooperative || Yukari::MultipleWriters(Source,
                Count)))
            {
                // Preserve Cross's groupshared objects, barriers and relaxed
                // Interlocked operations. Never stripe a cooperating group.
                if (Pipeline.HalfPairs)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Pipeline.CanStripe = false;
                Pipeline.NativeGroups = true;
                Pipeline.NativeSharedAtomics = Order.Shared != 0;
                if (!Yukari::NativeBarriers(Source, Order.BufferFence) ||
                    !Yukari::LowerBufferAccess(Source, Slots, Count, Pipeline,
                        false) || !Pipeline.Storage)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                ::UnrollSinglePassLoops(Source);
                Yukari::ExtendArithmetic(Source);
                Yukari::ScaleBinary(Source);
                std::lock_guard<std::mutex> Lock(Device->ComputeMutex);
                auto Result = Yukari::CreateComputeShader(
                    { Device, Cache, CachedOnly }, Source.data(),
                    Source.size(), Pipeline);
                if (Result == VK_SUCCESS)
                {
                    // Keep the logical control scope distinct from DXBC
                    // sync instructions left after dead-code elimination.
                    if (!Order.Workgroup && !Order.BufferFence &&
                        Order.Barriers && Order.LocalBarriers == Order.Barriers)
                    {
                        Yukari::Trace("SM5 local barriers=%u shared=0",
                            Order.Barriers);
                    }
                    Yukari::Trace("SM5 native sharedAtomics=%u "
                        "bufferAtomics=%u imageAtomics=0 barriers=%u "
                        "storageFence=%u uavs=%u", Order.Shared, Order.Storage,
                        Order.Barriers, Order.BufferFence ? 1u : 0u,
                        Pipeline.AliasCount + 1);
                }
                return Result;
            }
            if (LocalCalls)
            {
                Yukari::GroupPhases::CloseReturns(Source);
            }
            if (Pipeline.IndependentTile)
            {
                if (!Phases ||
                    !Count ||
                    Count != Buffers ||
                    Pipeline.SampleCount ||
                    Pipeline.UniformCount ||
                    !Yukari::GroupPhases::TileRows().Lower(
                        Source,
                        Pipeline,
                        Count))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Phases = false;
                Independent = true;
            }
            // Barrier-free invocations still observe their own stores on
            // back edges. Replaying an independent snapshot for each target
            // would otherwise lose those updates, even within one lane.
            if (Independent && Order.Eligible && !Order.Required &&
                Order.Loop && !Private && !Pipeline.WordImages &&
                !Pipeline.ImageOutput && Yukari::MultipleWriters(Source,
                    Count) && Yukari::GroupPhases::LoopFeedback(Source, Count))
            {
                Independent = false;
            }
            // A load before every store can use the immutable input view.
            // Test after specialization and descriptor coalescing. If one
            // view needs forwarding, tag every read/write halfword view in
            // the shared journal, including those used only for input first.
            if (HasHalf)
            {
                auto Main = Source.find("void comp_main()\n{\n");
                bool Forward = !Independent;
                uint32_t Mask = 0;
                for (uint32_t I = 0; I < Buffers; ++I)
                {
                    if (!Slots[I].Half)
                    {
                        continue;
                    }
                    auto Name = "YukariBinding" + std::to_string(I) + ".";
                    auto Write = Name + "Store";
                    auto First = Source.find(Write);
                    auto Last = Source.rfind(Name + "Load");
                    if (First == std::string::npos || Last == std::string::npos)
                    {
                        continue;
                    }
                    Mask |= 1u << I;
                    Forward |= First < Main ||
                        Source.find(Name + "Load") < Main ||
                        Last > Source.find(';', First) ||
                        (Order.Loop &&
                            Yukari::GroupPhases::RepeatedStore(Source, Write));
                }
                Pipeline.HalfFeedback = Forward ? Mask : 0;
            }
            // Schedule before lowering SSBO names so distinct writers get
            // individual output masks even with simple workgroup barriers.
            bool Replay = !Independent && Order.Eligible && Count &&
                !Pipeline.ImageOutput && (!Phases || LocalCalls ||
                    Yukari::MultipleWriters(Source, Count));
            // A shared tile can have multiple final views or packed CAS
            // updates without a loop-carried storage dependency. Rebuild
            // from SPIR-V to prove the lane operations before rewriting CAS
            // into loads/stores. Keep the generic scheduler as a fallback.
            if (TryPhases)
            {
                if (!Phases || Order.Required || Private)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                for (uint32_t I = 0; I < Count; ++I)
                {
                    auto Name = "YukariBinding" + std::to_string(I);
                    if (Source.find(Name + ".Load") != std::string::npos &&
                        (Source.find(Name + ".Store") != std::string::npos ||
                            Source.find(Name + ".Interlocked") !=
                                std::string::npos))
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                }
                Replay = false;
            }
            else if (Phases && Order.Workgroup && !Order.Shared &&
                !Order.Images && !Order.BufferFence && !Private &&
                !Pipeline.WordImages && Buffers == Count &&
                (Order.Storage || Replay))
            {
                VkPipeline_T Trial;
                auto Result = ::CompilePipeline(Device, Cache, Info, Trial,
                    true);
                if (Result == VK_SUCCESS)
                {
                    Pipeline = std::move(Trial);
                    return Result;
                }
                if (Result != VK_ERROR_FEATURE_NOT_PRESENT)
                {
                    return Result;
                }
            }
            if (Pipeline.Paired)
            {
                for (uint32_t Index = 0; Index < Count; ++Index)
                {
                    if (Slots[Index].Half)
                    {
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    }
                }
                if (Private || Count < 2 ||
                    !Yukari::GroupPhases::PairLanes(
                        Source,
                        Pipeline,
                        Order,
                        Count))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
            }
            else if ((Packed || Order.Required || Replay ||
                Pipeline.HalfFeedback) &&
                !Yukari::GroupPhases::Schedule(Source, Pipeline, Order, Count,
                    &Compiler, Subgroups ? &Compiler.Program : nullptr))
            {
                Yukari::Trace("Unsupported ordered execution");
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (Pipeline.Ordered &&
                !Pipeline.Paired &&
                !Point &&
                !Pipeline.CheckpointWords)
            {
                Yukari::GroupPhases::LaneState::ClearRows(Source, Pipeline);
            }
            // With no lane-varying input, concurrent stores can target the
            // same word (FXC X3583). Run every logical invocation in order,
            // retaining early returns and all writes, not just one winner.
            if (Independent && !Pipeline.Ordered && !Private && Buffers &&
                Buffers == Count && !Pipeline.GlobalId && !Pipeline.LocalId &&
                !Pipeline.LocalIndex && Pipeline.LocalSizeX *
                    Pipeline.LocalSizeY * Pipeline.LocalSizeZ > 1 &&
                Source.find(".Store") != std::string::npos &&
                Source.find(".Load") == std::string::npos &&
                Source.find(".Interlocked") == std::string::npos)
            {
                auto Serial = Order;
                Serial.Eligible = true;
                Yukari::GroupPhases::Schedule(Source, Pipeline, Serial, Count);
            }
            if (Independent && !Pipeline.Ordered && !Pipeline.WordImages &&
                Count)
            {
                Yukari::ForwardLiteralWords(Source, Count);
                if (Yukari::MultipleWriters(Source, Count))
                {
                    Yukari::GroupPhases::SnapshotOrder(Source, Count,
                        Pipeline);
                }
            }
            if ((Pipeline.ImageOutput && !Yukari::LowerStorageImage(
                    Source, Pipeline)) ||
                (Count && !Yukari::LowerBufferAccess(Source, Slots, Count,
                    Pipeline, Independent || Pipeline.Ordered || TryPhases)))
            {
                Yukari::Trace("Unsupported storage access");
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            // CS4 supports native reductions but restricts shared writes to
            // SV_GroupIndex. Both paths can serialize a shared permutation.
            Pipeline.GroupPhases = Pipeline.Ordered ? !Pipeline.Paired :
                Phases && (!TryPhases || !LocalCalls) &&
                Yukari::GroupPhases::Lower(Source, Pipeline, Comparisons,
                    Point);
            if (Phases &&
                !Pipeline.Ordered &&
                !Pipeline.GroupPhases &&
                Pipeline.Storage &&
                !Pipeline.ImageOutput)
            {
                Independent = Yukari::GroupPhases::TileExchange().Lower(
                    Source, Pipeline);
                if (!Independent && (!TryPhases || !LocalCalls))
                {
                    Yukari::GroupPhases::PhaseLoops Loops;
                    Pipeline.GroupPhases = Loops.Lower(Source, Pipeline,
                        Compiler, Words.data(), Words.size());
                }
            }
            if (TryPhases && !Independent && !Pipeline.GroupPhases)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (!Independent &&
                !Pipeline.Ordered &&
                !Pipeline.GroupPhases &&
                Order.Eligible &&
                Pipeline.Storage &&
                !Pipeline.ImageOutput)
            {
                Yukari::GroupPhases::Schedule(Source, Pipeline, Order, Count);
            }
            if (Independent && !Renamed && !Pipeline.Ordered &&
                Pipeline.Storage && !Pipeline.ImageOutput &&
                !Pipeline.WordImages && Stage.pSpecializationInfo)
            {
                Yukari::BindScalarConstants(Compiler, Words.data(),
                    Words.size(), Pipeline, Source);
            }
            if (Independent && !Private && !Pipeline.Ordered &&
                Pipeline.GlobalId && Pipeline.Storage && Buffers == 1 &&
                !Pipeline.InputCount && !Pipeline.WordImages &&
                !Pipeline.AliasCount && !Order.Storage &&
                Pipeline.Lanes == 1 && !HasHalf &&
                Pipeline.LocalSizeY == 1 && Pipeline.LocalSizeZ == 1)
            {
                Pipeline.LinearOutput = Yukari::WritesGlobalX(
                    Compiler, List.front(), Words);
            }
            if (Pipeline.CheckpointWords && (!Pipeline.Storage ||
                Pipeline.Lanes != 1 || Pipeline.MaskedStores ||
                Pipeline.WordImages || Pipeline.SampleCount ||
                !Pipeline.PrivateWords))
            {
                Yukari::Trace("Unsupported checkpoint storage");
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (Pipeline.Paired)
            {
                if (Pipeline.Lanes != 1 || !Pipeline.MaskedStores)
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Yukari::Trace(
                    "Paired storage sharedAtomics=%u bufferAtomics=%u "
                    "imageAtomics=%u barriers=%u storageFence=%u",
                    Order.Shared,
                    Order.Storage,
                    Order.Images,
                    Order.Barriers,
                    Order.BufferFence ? 1u : 0u);
            }
            else if (Point && !Independent && !Pipeline.GroupPhases)
            {
                Yukari::Trace("Unsupported workgroup synchronization");
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (Pipeline.Storage && Point && (Pipeline.GroupPhases ||
                Pipeline.MaskedStores || Pipeline.Lanes != 1 ||
                !Yukari::LowerPointStore(Source)))
            {
                if (!::PassStream(Source))
                {
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                }
                Pipeline.ScatterLimit = 96;
                if (Independent &&
                    !Pipeline.Ordered &&
                    !Pipeline.GroupPhases &&
                    !Pipeline.WordImages &&
                    !Pipeline.SampleCount)
                {
                    Pipeline.PointBound = ::CountPoints(Source, Pipeline.Lanes);
                    Pipeline.SliceLanes = !Pipeline.PointBound &&
                        (Yukari::GroupPhases::RepeatedStore(
                            Source, "YukariOutput.Store") ||
                            Yukari::GroupPhases::RepeatedStore(
                                Source, "YukariHalfLane("));
                }
            }
            ::UnrollSinglePassLoops(Source);
            Yukari::ExtendArithmetic(Source);
            Yukari::ScaleBinary(Source);
            std::shared_ptr<ComputeTranslation> Translation;
            if (Reusable &&
                !Pipeline.Ordered &&
                !Pipeline.GroupPhases &&
                Source.size() <= ComputeTranslation::Budget -
                    Module->WordCount * sizeof(uint32_t))
            {
                try
                {
                    Translation = std::make_shared<ComputeTranslation>();
                    Translation->Module.assign(
                        Module->Words(),
                        Module->Words() + Module->WordCount);
                    Translation->Source = Source;
                    Translation->Entry = Stage.pName;
                    Translation->Key = Key;
                    Translation->Program = Pipeline;
                }
                catch (std::bad_alloc const&)
                {
                    Translation.reset();
                }
            }
            // Translation is independent. Protect native shader reuse and
            // publication as one operation, including the stream helper PS.
            std::lock_guard<std::mutex> Lock(Device->ComputeMutex);
            auto Status = Yukari::CreateComputeShader(
                { Device, Cache, CachedOnly },
                Source.data(),
                Source.size(),
                Pipeline);
            if (Status == VK_SUCCESS && Translation)
            {
                auto& Next = Device->NextTranslation;
                Device->Translations[Next] = std::move(Translation);
                Next = (Next + 1) % ARRAYSIZE(Device->Translations);
            }
            return Status;
        }
        catch (std::bad_alloc const&)
        {
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        catch (std::exception const& Error)
        {
            Yukari::Trace("SPIR-V translation rejected: %s", Error.what());
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
    }
}

static VkResult BuildComputePipeline(VkDevice Device, VkPipelineCache Cache,
    VkComputePipelineCreateInfo const& Info, VkPipeline_T& Pipeline)
{
    if (Device->Native.Options.ShaderModel() == 50)
    {
        VkPipeline_T Trial;
        auto Result = ::CompilePipeline(Device, Cache, Info, Trial,
            false, true);
        if (Result == VK_SUCCESS)
        {
            // Distinct descriptor slots can refer to the same bound range.
            // Retain the GPU replay program for such submissions only.
            if (Trial.NativeGroups && (Trial.AliasCount || Trial.InputCount))
            {
                try
                {
                    auto Replay = std::make_shared<VkPipeline_T>();
                    auto Status = ::CompilePipeline(Device, Cache, Info,
                        *Replay);
                    if (Status == VK_SUCCESS)
                    {
                        Yukari::Trace("SM5 alias replay ready local=%u,%u,%u",
                            Replay->LocalSizeX, Replay->LocalSizeY,
                            Replay->LocalSizeZ);
                        Trial.Replay = std::move(Replay);
                    }
                    else if (Status != VK_ERROR_FEATURE_NOT_PRESENT)
                    {
                        return Status;
                    }
                }
                catch (std::bad_alloc const&)
                {
                    return VK_ERROR_OUT_OF_HOST_MEMORY;
                }
            }
            Pipeline = std::move(Trial);
            return VK_SUCCESS;
        }
        if (Result != VK_ERROR_FEATURE_NOT_PRESENT &&
            Result != VK_PIPELINE_COMPILE_REQUIRED)
        {
            return Result;
        }
    }
    auto Result = ::CompilePipeline(Device, Cache, Info, Pipeline);
    // A single group per batch requires a complete readback of every
    // output at each group boundary. Keep the validated ordered program
    // when the partition is unavailable or a later dispatch rejects it.
    if (Result == VK_SUCCESS &&
        Pipeline.OrderedBatch == 1 &&
        Pipeline.MaskedStores &&
        !Pipeline.JournalBytes &&
        !Pipeline.CheckpointWords &&
        Pipeline.Lanes == 1)
    {
        VkPipeline_T Trial;
        Trial.Paired = true;
        auto Status = ::CompilePipeline(Device, Cache, Info, Trial);
        if (Status == VK_SUCCESS && Trial.Paired)
        {
            try
            {
                Trial.Replay = std::make_shared<VkPipeline_T>(
                    std::move(Pipeline));
                Pipeline = std::move(Trial);
            }
            catch (std::bad_alloc const&)
            {
                // The original pipeline is still usable.
            }
        }
        else if (Status != VK_SUCCESS &&
            Status != VK_ERROR_FEATURE_NOT_PRESENT &&
            Status != VK_PIPELINE_COMPILE_REQUIRED &&
            Status != VK_ERROR_OUT_OF_HOST_MEMORY &&
            Status != VK_ERROR_OUT_OF_DEVICE_MEMORY)
        {
            return Status;
        }
    }
    return Result;
}

// Keep one fully validated program per device. Native shader references are
// copied under the creation gate. Dispatch parameters are updated under the
// submission gate, just as for two submissions of the same pipeline.
struct Yukari::ComputeTemplate
{
    uint64_t Module = 0;
    uint64_t Layout = 0;
    uint64_t Cache = 0;
    VkPipelineCreateFlags Flags = 0;
    std::string Entry;
    VkPipeline_T Program;
};

static VkResult CreateComputePipeline(VkDevice Device, VkPipelineCache Cache,
    VkComputePipelineCreateInfo const& Info, VkPipeline_T& Pipeline)
{
    auto const& Stage = Info.stage;
    auto Module = Yukari::FromHandle<VkShaderModule_T>(Stage.module);
    auto Layout = Yukari::FromHandle<VkPipelineLayout_T>(Info.layout);
    if (!Device->CacheControl || !Module || !Layout ||
        Layout->Device != Device || !Stage.pName || Stage.flags ||
        Stage.stage != VK_SHADER_STAGE_COMPUTE_BIT || Stage.pNext ||
        Info.pNext || Stage.pSpecializationInfo ||
        ::strnlen_s(Stage.pName, 257) > 256)
    {
        return ::BuildComputePipeline(Device, Cache, Info, Pipeline);
    }
    auto Identity = Yukari::CacheIdentity(Cache);
    constexpr VkPipelineCreateFlags Hints = Yukari::ControlFlags |
        VK_PIPELINE_CREATE_ALLOW_DERIVATIVES_BIT |
        VK_PIPELINE_CREATE_DERIVATIVE_BIT;
    auto Flags = Info.flags & ~Hints;
    if (Info.flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT)
    {
        std::lock_guard<std::mutex> Lock(Device->ComputeMutex);
        auto const& Last = Device->LastCompute;
        if (Last && Last->Cache == Identity &&
            Last->Layout == Layout->Identity &&
            Last->Module == Module->Identity &&
            Last->Flags == Flags && Last->Entry == Stage.pName)
        {
            Pipeline = Last->Program;
            Yukari::Trace("Compute template hit explicit=%u", Cache ? 1u : 0u);
            return VK_SUCCESS;
        }
    }
    auto Result = ::BuildComputePipeline(Device, Cache, Info, Pipeline);
    if (Result == VK_SUCCESS)
    {
        try
        {
            auto Last = std::make_shared<Yukari::ComputeTemplate>();
            Last->Module = Module->Identity;
            Last->Layout = Layout->Identity;
            Last->Cache = Identity;
            Last->Entry = Stage.pName;
            Last->Flags = Flags;
            std::lock_guard<std::mutex> Lock(Device->ComputeMutex);
            Last->Program = Pipeline;
            Device->LastCompute = std::move(Last);
        }
        catch (std::bad_alloc const&)
        {
            // Retaining a fast path is optional after successful creation.
        }
    }
    return Result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateComputePipelines(
    VkDevice device,
    VkPipelineCache pipelineCache,
    uint32_t createInfoCount,
    VkComputePipelineCreateInfo const* pCreateInfos,
    VkAllocationCallbacks const* pAllocator,
    VkPipeline* pPipelines)
{
    VkResult Status = VK_SUCCESS;
    for (uint32_t N = 0; N < createInfoCount; ++N)
    {
        pPipelines[N] = VK_NULL_HANDLE;
    }
    for (uint32_t Index = 0; Index < createInfoCount; ++Index)
    {
        auto const& Info = pCreateInfos[Index];
        // A no-compile miss is certain before translation only if neither
        // the application nor the device can supply a compiled stage.
        bool Cold = false;
        if (!pipelineCache && device->CacheControl && (Info.flags &
            VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT))
        {
            std::lock_guard<std::mutex> Lock(device->CacheMutex);
            Cold = !device->CachedBytes;
        }
        auto Pipeline = Cold ? nullptr : Yukari::Allocate<VkPipeline_T>(
            pAllocator);
        VkResult Result = Cold ? VK_PIPELINE_COMPILE_REQUIRED : Pipeline ?
            ::CreateComputePipeline(device, pipelineCache, Info, *Pipeline) :
            VK_ERROR_OUT_OF_HOST_MEMORY;
        if (Result != VK_SUCCESS)
        {
            Yukari::Trace("Compute pipeline rejected: %d", Result);
            Yukari::Free(Pipeline, pAllocator);
            Status = Result;
            if (Info.flags & VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT)
            {
                break;
            }
            continue;
        }
        pPipelines[Index] = Yukari::ToHandle<VkPipeline>(Pipeline);
    }
    return Status;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyPipeline(
    VkDevice device,
    VkPipeline pipeline,
    VkAllocationCallbacks const* pAllocator)
{
    auto Object = Yukari::FromHandle<VkPipeline_T>(pipeline);
    if (Object && (Object->LocalSizeX || Object->FragmentWriter))
    {
        // The runtime can intern shader objects across pipelines. Match
        // the creation gate; never hold it during application callbacks.
        std::lock_guard<std::mutex> Lock(device->ComputeMutex);
        Object->FragmentWriter.reset();
        Object->Replay.reset();
        Object->Geometry.Reset();
        Object->Shader.Reset();
        Object->PixelShader.Reset();
        Object->Expand.Reset();
        Object->Pack.Reset();
    }
    Yukari::Free(Object, pAllocator);
}
