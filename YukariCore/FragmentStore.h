/*
 * PROJECT:    Yukari
 * FILE:       FragmentStore.h
 * PURPOSE:    Scatter fragment buffer and image stores on feature level 10
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "ComputeStorage.h"

namespace Yukari
{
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
