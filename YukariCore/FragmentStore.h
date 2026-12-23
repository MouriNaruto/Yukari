/*
 * PROJECT:    Yukari
 * FILE:       FragmentStore.h
 * PURPOSE:    Scatter fragment buffer and image stores on feature level 10
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "ComputeStorage.h"
#include <charconv>

namespace Yukari
{
    // One relaxed add per invocation, with no observation of the old value.
    // Stronger ordering and explicit early tests cannot use the reduction.
    inline bool RelaxedFragmentAdd(uint32_t const* Words, size_t Count)
    {
        uint32_t Semantics = 0;
        for (size_t I = 5; I < Count; I += Words[I] >> 16)
        {
            auto Code = Words + I;
            auto Length = Code[0] >> 16;
            if (!Length || Length > Count - I)
            {
                return false;
            }
            auto Op = static_cast<spv::Op>(Code[0] & 0xffff);
            if (Op == spv::OpExecutionMode && Length >= 3 &&
                Code[2] == spv::ExecutionModeEarlyFragmentTests)
            {
                return false;
            }
            if (Op == spv::OpAtomicIAdd)
            {
                if (Semantics || Length != 7)
                {
                    return false;
                }
                Semantics = Code[5];
            }
        }
        for (size_t I = 5; Semantics && I < Count; I += Words[I] >> 16)
        {
            auto Code = Words + I;
            if (Code[0] == ((4u << 16) | spv::OpConstant) &&
                Code[2] == Semantics)
            {
                return !Code[3];
            }
        }
        return false;
    }

    inline VkResult LowerFragmentCounter(
        VkDevice Device,
        VkPipelineCache Cache,
        ResourceSlot const& Slot,
        VkPipeline_T& Pipeline,
        std::string& Source)
    {
        constexpr char Entry[] = "void frag_main()\n{\n";
        constexpr char Type[] = "    uint ";
        constexpr char Add[] = " = 0u;\n    YukariBinding0.InterlockedAdd(";
        auto Body = Source.find(Entry);
        auto Call = Source.find(Add);
        if (Body >= Call || Call == std::string::npos || Slot.Half ||
            Pipeline.Discard || Pipeline.Coverage || Pipeline.CoverageInput ||
            Pipeline.RasterSamples != VK_SAMPLE_COUNT_1_BIT ||
            Device->Native.Compute == ComputeMode::Unavailable ||
            Source.find("discard") != std::string::npos ||
            Source.find(".Interlocked", Call + sizeof(Add)) !=
                std::string::npos)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        // Cross emits the dead return temporary directly before the call.
        auto First = Body + sizeof(Entry) - 1;
        auto Begin = First + sizeof(Type) - 1;
        if (Begin >= Call || Source.compare(First, sizeof(Type) - 1, Type))
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        auto Name = Source.substr(Begin, Call - Begin);
        auto End = Source.data() + Source.size();
        uint32_t Offset = 0;
        auto Address = std::from_chars(Source.data() + Call + sizeof(Add) - 1,
            End, Offset);
        if (Name.empty() || Name.find_first_not_of("_0123456789") !=
            std::string::npos || Address.ec != std::errc() || Offset % 4 ||
            Offset >= MaxStorageBytes || End - Address.ptr < 2 ||
            ::memcmp(Address.ptr, ", ", 2))
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        uint32_t Delta = 0;
        auto Value = std::from_chars(Address.ptr + 2, End, Delta);
        auto Tail = "u, " + Name + ");\n";
        auto At = Value.ptr - Source.data();
        if (Value.ec != std::errc() || Source.compare(At, Tail.size(), Tail) ||
            Source.find(Name, At + Tail.size()) != std::string::npos)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        Source.erase(First, At + Tail.size() - First);
        // A single GPU invocation combines the previous word with the
        // primitive coverage accumulated by the hardware occlusion query.
        std::string Increment = R"(
Buffer<uint> YukariData0 : register(t0);
RWByteAddressBuffer YukariOutput : register(u0);
void comp_main()
{
    uint Sum = YukariData0[0] + YukariSpecBits[0].x * YukariSpecBits[0].y;
    YukariOutput.Store(0u, Sum);
}
[numthreads(1, 1, 1)]
void main()
{
    comp_main();
}
)";
        if (Device->Native.Compute == ComputeMode::IndependentVertices &&
            !LowerPointStore(Increment))
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        auto Writer = std::make_shared<VkPipeline_T>();
        Writer->LocalSizeX = Writer->LocalSizeY = 1;
        Writer->Storage = true;
        Writer->InputCount = 1;
        Writer->Output = Writer->Inputs[0] = Slot;
        Writer->Scalars.Words[0] = Delta;
        std::lock_guard<std::mutex> Lock(Device->ComputeMutex);
        auto Result = CreateComputeShader(
            { Device, Cache, Pipeline.CachedOnly }, Increment.data(),
            Increment.size(), *Writer);
        if (Result == VK_SUCCESS)
        {
            Pipeline.FragmentCounter = Offset;
            Pipeline.FragmentWriter = std::move(Writer);
            Trace("Fragment counter offset=%u delta=%u", Offset, Delta);
        }
        return Result;
    }

    // One terminal write into a storage image and no color outputs. Reuse
    // the compute format codec, including its coordinate and bounds checks.
    // The sole attachment records address, low word, validity and high word.
    inline bool FragmentImageRecord(std::string& Source, VkFormat Format)
    {
        bool Query = false;
        if (Source.find("YukariFragment") != std::string::npos ||
            Source.find("discard") != std::string::npos ||
            !LowerWordImage(Source, 0, 0, Format, VK_IMAGE_VIEW_TYPE_2D,
                false, Query) ||
            ReplaceAccess(Source,
                "RWByteAddressBuffer YukariBinding0 : register(u0);",
                "") != 1)
        {
            return false;
        }
        bool Pair = TexelBytes(Format) == 8;
        std::string Store = Pair ? "YukariBinding0.Store2(" :
            "YukariBinding0.Store(";
        auto At = Source.find("YukariBinding0");
        auto End = Source.find(';', At);
        auto Body = Source.find("void frag_main()\n{");
        auto Entry = Source.rfind("void main(");
        auto Open = Source.find(")\n{", Entry);
        auto Call = Source.rfind("\n    frag_main();\n}");
        if (At == std::string::npos || Body >= At || End >= Entry ||
            Open >= Call || Call == std::string::npos ||
            Source.compare(At, Store.size(), Store) ||
            Source.rfind('\n', At) + 5 != At ||
            Source.find("YukariBinding0", At + 1) != std::string::npos ||
            Source.find("\n}", Body) != End + 1)
        {
            return false;
        }
        Source.insert(Call + sizeof("\n    frag_main();") - 1,
            "\n    return YukariFragmentValue;");
        Source.insert(Open + 1, " : SV_Target0");
        Source.replace(Entry, 4, "uint4");
        Source.replace(At, Store.size(), "YukariFragmentWrite(");
        static_assert(BlendSlot == 12);
        Source.insert(0, std::string(
            "cbuffer YukariFragmentSize : register(b12) "
            "{ uint4 YukariImages[1]; };\n"
            "static uint4 YukariFragmentValue = 0u;\n"
            "void YukariFragmentWrite(uint Address, ") +
            (Pair ? "uint2" : "uint") + " Data)\n{\n"
            "    YukariFragmentValue = uint4(Address, Data.x, 1u, " +
            (Pair ? "Data.y" : "0u") + ");\n}\n");
        return true;
    }

    // Store one address/value pair per covered pixel in a private integer
    // attachment. The draw is split by primitive so overlapping fragments
    // cannot erase unrelated stores. A separate GPU pass publishes the
    // words without a pixel UAV or a CPU interpretation of shader results.
    inline bool FragmentBufferRecord(
        VkPipeline_T const& Pipeline,
        std::string& Source)
    {
        std::string Store = "YukariBinding0.Store(";
        auto At = Source.find(Store);
        constexpr char Entry[] = "void frag_main()\n{\n";
        auto Main = Source.find(Entry);
        auto Output = Source.find("struct SPIRV_Cross_Output\n{");
        auto Open = Source.find('{', Output);
        auto End = Source.rfind("return stage_output;");
        if (Main == std::string::npos || Open >= Main || At <= Main ||
            End == std::string::npos || At >= End ||
            Source.find_first_of("{}", Main + sizeof(Entry) - 1) < At ||
            Source.rfind('\n', At) + 5 != At ||
            Source.find("YukariBinding0.") != At ||
            Source.find("YukariBinding0.", At + 1) != std::string::npos ||
            Source.find("YukariFragment") != std::string::npos ||
            Source.find("SV_Target1") != std::string::npos ||
            Source.find("discard") != std::string::npos ||
            Pipeline.BlendTargets != 1 || Pipeline.Blends[0].colorWriteMask != 15)
        {
            return false;
        }
        Source.insert(End, "stage_output.YukariFragmentRecord = "
            "YukariFragmentValue;\n    ");
        Source.replace(At, Store.size(), "YukariFragmentWrite(");
        Source.insert(Open + 1,
            "\n    uint4 YukariFragmentRecord : SV_Target1;");
        Source.insert(0, R"(
static uint4 YukariFragmentValue;
void YukariFragmentWrite(uint Address, uint Data)
{
    YukariFragmentValue = uint4(Address, Data, 1u, 0u);
}
)");

        return true;
    }

    inline VkResult LowerFragmentStore(
        VkDevice Device,
        VkPipelineCache Cache,
        ResourceSlot const& Slot,
        VkPipeline_T& Pipeline,
        std::string& Source,
        VkFormat Format)
    {
        if (!Slot.Image && Source.find("YukariBinding0.Store(") ==
            std::string::npos)
        {
            return VK_SUCCESS;
        }
        if (Pipeline.Discard || Pipeline.Blending || Pipeline.AlphaToCoverage ||
            Pipeline.Coverage || Pipeline.CoverageInput ||
            Pipeline.RasterSamples != VK_SAMPLE_COUNT_1_BIT ||
            Device->Native.Compute == ComputeMode::Unavailable)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        bool Recorded = Slot.Image ? FragmentImageRecord(Source, Format) :
            FragmentBufferRecord(Pipeline, Source);
        if (!Recorded)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        static_assert(FirstTexture == 24);
        std::string Scatter = R"(
Texture2D<uint4> YukariRecords : register(t24);
RWByteAddressBuffer YukariOutput : register(u0);
static uint3 gl_GlobalInvocationID;
struct SPIRV_Cross_Input
{
    uint3 gl_GlobalInvocationID : SV_DispatchThreadID;
};
void comp_main()
{
    uint4 Record = YukariRecords.Load(int3(gl_GlobalInvocationID.xy, 0));
    bool Valid = Record.z != 0u && (Record.x & 3u) == 0u;
    uint Lane = gl_GlobalInvocationID.z;
    uint Address = Record.x + Lane * 4u;
    YukariOutput.Store(Valid ? Address : 0xfffffffcu,
        Lane == 0u ? Record.y : Record.w);
}
[numthreads(1, 1, 1)]
void main(SPIRV_Cross_Input Input)
{
    gl_GlobalInvocationID = Input.gl_GlobalInvocationID;
    comp_main();
}
)";
        if (Device->Native.Compute == ComputeMode::IndependentVertices &&
            !LowerPointStore(Scatter))
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        auto Writer = std::make_shared<VkPipeline_T>();
        Writer->LocalSizeX = Writer->LocalSizeY = 1;
        Writer->Storage = Writer->GlobalId = true;
        Writer->SampleCount = 1;
        Writer->Dimensions[0] = VK_IMAGE_VIEW_TYPE_2D;
        Writer->Output = Slot;
        if (Slot.Image)
        {
            Writer->ImageFormats[0] = Format;
            Writer->ImageTypes[0] = VK_IMAGE_VIEW_TYPE_2D;
        }
        std::lock_guard<std::mutex> Lock(Device->ComputeMutex);
        auto Result = CreateComputeShader(
            { Device, Cache, Pipeline.CachedOnly }, Scatter.data(),
            Scatter.size(), *Writer);
        if (Result == VK_SUCCESS)
        {
            Pipeline.FragmentWriter = std::move(Writer);
            Trace("Fragment store target=%u set=%u slot=%u element=%u",
                Slot.Image ? 0u : 1u, Slot.Set, Slot.Binding, Slot.Element);
        }
        return Result;
    }
}
