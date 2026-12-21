/*
 * PROJECT:    Yukari
 * FILE:       FragmentStore.h
 * PURPOSE:    Scatter single-word fragment stores on feature level 10
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "ComputeStorage.h"

namespace Yukari
{
    // Store one address/value pair per covered pixel in a private integer
    // attachment. The draw is split by primitive so overlapping fragments
    // cannot erase unrelated stores. A separate GPU pass publishes the
    // words without a pixel UAV or a CPU interpretation of shader results.
    inline VkResult LowerFragmentStore(
        VkDevice Device,
        VkPipelineCache Cache,
        ResourceSlot const& Slot,
        VkPipeline_T& Pipeline,
        std::string& Source)
    {
        std::string Store = "YukariBinding0.Store(";
        auto At = Source.find(Store);
        if (At == std::string::npos)
        {
            return VK_SUCCESS;
        }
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
            Pipeline.Discard || Pipeline.BlendTargets != 1 ||
            Pipeline.Blends[0].colorWriteMask != 15 || Pipeline.Blending ||
            Pipeline.AlphaToCoverage || Pipeline.Coverage ||
            Pipeline.RasterSamples != VK_SAMPLE_COUNT_1_BIT ||
            Device->Native.Compute == ComputeMode::Unavailable)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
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
    YukariOutput.Store(Valid ? Record.x : 0xfffffffcu, Record.y);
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
        std::lock_guard<std::mutex> Lock(Device->ComputeMutex);
        auto Result = CreateComputeShader(
            { Device, Cache, Pipeline.CachedOnly }, Scatter.data(),
            Scatter.size(), *Writer);
        if (Result == VK_SUCCESS)
        {
            Pipeline.FragmentWriter = std::move(Writer);
            Trace("Fragment store target=1 set=%u slot=%u element=%u",
                Slot.Set, Slot.Binding, Slot.Element);
        }
        return Result;
    }
}
