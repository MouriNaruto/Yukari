/*
 * PROJECT:    Yukari
 * FILE:       VertexStore.h
 * PURPOSE:    Bounded vertex storage writes without graphics UAVs
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "Graphics.h"
#include "StorageAccess.h"
#include <charconv>

namespace Yukari
{
    // Execute the same vertex entry on a point list, once per destination
    // word. The application draw and every writer read the same snapshot.
    // No store may feed a later load, even on a second loop iteration.
    inline bool LowerVertexStores(
        std::string& Source,
        ResourceSlot const& Slot,
        VkPipeline_T& Pipeline)
    {
        constexpr char Store[] = "YukariBinding0.Store(";
        auto At = Source.find(Store);
        if (At == std::string::npos)
        {
            return true;
        }
        auto Body = Source.find("void vert_main()\n{");
        auto End = Source.find("\n}", Body);
        auto Read = Source.find("YukariBinding0.Load");
        if (Body >= At || End == std::string::npos ||
            (Read != std::string::npos && Read < Body) ||
            Source.find("YukariBinding0.Load", At) != std::string::npos ||
            Source.find("YukariVertexStore") != std::string::npos ||
            Source.find("SV_InstanceID") != std::string::npos ||
            Source.find("for (", Body) < End ||
            Source.find("while (", Body) < End ||
            Source.find("Barrier") != std::string::npos ||
            Pipeline.InputCount || Pipeline.FragmentWriter ||
            Pipeline.PrimitiveRestart || Slot.Half)
        {
            return false;
        }
        for (uint32_t N = 0; N < VertexSlots; ++N)
        {
            if (Pipeline.InstanceRate[N] && Pipeline.AttributeEnd[N])
            {
                return false;
            }
        }
        uint32_t First = MaxStorageBytes;
        uint32_t Last = 0;
        while (At != std::string::npos)
        {
            if (At >= End)
            {
                return false;
            }
            At += sizeof(Store) - 1;
            uint32_t Byte = 0;
            auto Result = std::from_chars(Source.data() + At,
                Source.data() + End, Byte);
            if (Result.ec != std::errc() || *Result.ptr != ',' ||
                Byte % 4 || Byte >= MaxStorageBytes)
            {
                return false;
            }
            First = std::min(First, Byte);
            Last = std::max(Last, Byte);
            At = Source.find(Store, At);
        }
        constexpr uint32_t MaxWords = 64;
        if (Last - First >= MaxWords * 4)
        {
            return false;
        }
        Pipeline.Output = Slot;
        Pipeline.VertexOffset = First;
        Pipeline.VertexWords = (Last - First) / 4 + 1;
        ReplaceAccess(Source, Store, "YukariVertexStore(");
        Source.insert(0, R"(
static uint YukariVertexStoreByte;
static uint YukariVertexStoreValue;
static bool YukariVertexStoreValid;
void YukariVertexStore(uint Address, uint Data)
{
    if (Address == YukariVertexStoreByte)
    {
        YukariVertexStoreValue = Data;
        YukariVertexStoreValid = true;
    }
}
)");
        return true;
    }

    inline VkResult CompileVertexStores(
        NativeDevice const& Native,
        VkPipelineCache Cache,
        VkPipeline_T const& Pipeline,
        std::string& Raster,
        ComPtr<ID3DBlob>& Code)
    {
        auto Source = Raster;
        auto Entry = Source.rfind(" main(");
        if (Entry == std::string::npos)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        auto Start = Entry + 6;
        auto End = Source.find(')', Start);
        auto Args = Source.substr(Start, End - Start);
        if (!Args.empty() && Args != "SPIRV_Cross_Input stage_input")
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        // A storage-only shader may leave Position undefined. WARP
        // cannot rasterize a vertex signature without SV_Position. Give
        // that undefined result a clipped value; stores still run below.
        if (Source.find(" : SV_Position;") == std::string::npos)
        {
            auto Close = Raster.rfind("\n}");
            if (Entry < 4 || Raster.compare(Entry - 4, 4, "void") ||
                End >= Close || Close == std::string::npos)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            Raster.insert(Close, "\n    return float4(2, 2, 0, 1);");
            Raster.insert(End + 1, " : SV_Position");
            Raster.replace(Entry - 4, 4, "float4");
        }
        Source.replace(Entry + 1, 4, "YukariVertexStoreMain");
        Source += R"(
struct YukariVertexStorePoint
{
    nointerpolation uint Data : TEXCOORD0;
    float4 Position : SV_Position;
};
YukariVertexStorePoint main()";
        if (!Args.empty())
        {
            Source += Args + ", ";
        }
        Source += "uint Invocation : SV_InstanceID)\n{\n"
            "    uint Word = Invocation % " +
            std::to_string(Pipeline.VertexWords) + "u;\n"
            "    YukariVertexStoreByte = " +
            std::to_string(Pipeline.VertexOffset) + "u + Word * 4u;\n"
            "    YukariVertexStoreValue = 0u;\n"
            "    YukariVertexStoreValid = false;\n"
            "    YukariVertexStoreMain(" +
            (Args.empty() ? "" : "stage_input") + ");\n"
            "    YukariVertexStorePoint Result;\n"
            "    Result.Data = YukariVertexStoreValue;\n"
            "    float X = (float(Word) + 0.5f) * 2.0f / " +
            std::to_string(Pipeline.VertexWords) + ".0f - 1.0f;\n"
            "    Result.Position = float4(YukariVertexStoreValid ? X : 2.0f, "
            "0.0f, 0.5f, 1.0f);\n    return Result;\n}\n";
        return CompileCached(Native, Cache, Pipeline.CachedOnly,
            VK_SHADER_STAGE_VERTEX_BIT, Source.data(), Source.size(), Code);
    }
}
