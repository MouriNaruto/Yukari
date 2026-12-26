/*
 * PROJECT:    Yukari
 * FILE:       PairedLanes.h
 * PURPOSE:    Checked parallel execution of disjoint storage journals
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "OrderedGroups.h"

namespace Yukari::GroupPhases
{
    // Only scalar leaves accessed by index can be privatized. Keep the
    // array shared by both invocations across all barrier phases.
    inline bool PairShared(
        std::string const& Declarations,
        std::string& Body,
        std::string& Locals)
    {
        for (size_t Start = 0; Start < Declarations.size();)
        {
            auto End = Declarations.find('\n', Start);
            auto Left = Declarations.find('[', Start);
            if (End == std::string::npos ||
                Left >= End ||
                Declarations.compare(Start, 5, "uint "))
            {
                return false;
            }
            auto Name = Declarations.substr(Start + 5, Left - Start - 5);
            auto Right = Declarations.find(']', Left);
            if (!Identifier(Name) || Right >= End ||
                Declarations.compare(Right + 1, 4, " = ("))
            {
                return false;
            }
            Locals += "uint " + Name + "[2] = (uint[2])0;\n";
            size_t At = 0;
            while ((At = FindName(Body, Name, At)) != std::string::npos)
            {
                At += Name.size();
                auto Close = Body.find(']', At);
                if (Close == std::string::npos || Body[At] != '[')
                {
                    return false;
                }
                auto Index = Body.substr(At + 1, Close - At - 1);
                if (!Identifier(Index))
                {
                    return false;
                }
                auto Call = "YukariSlot(" + Index + ", YukariLocal)";
                Body.replace(At + 1, Index.size(), Call);
                At += Call.size() + 2;
            }
            Start = End + 1;
        }
        return true;
    }

    inline bool PairStorage(
        std::string& Body,
        std::string& Helpers,
        std::string& Flush,
        uint32_t Count,
        uint32_t Images)
    {
        for (uint32_t Index = 0; Index < Count; ++Index)
        {
            auto Id = std::to_string(Index);
            auto Name = "YukariBinding" + Id;
            auto Write = "YukariWrite" + Id;
            auto Read = "YukariRead" + Id;
            auto Words = "YukariWords" + Id;
            auto Dirty = "YukariDirty" + Id;
            std::string Domain = Index < Count - Images ?
                "YukariLinear" : "YukariPixels";
            if (FindName(Body, Write) != std::string::npos ||
                FindName(Body, Read) != std::string::npos ||
                FindName(Body, Words) != std::string::npos ||
                FindName(Body, Dirty) != std::string::npos ||
                !ReplaceAccess(Body, Name + ".Store(", Write + "("))
            {
                return false;
            }
            Helpers += "static uint2 " + Words + " = 0u;\n"
                "static uint2 " + Dirty + " = 0u;\n"
                "void " + Write + "(uint Address, uint Value)\n{\n"
                "    uint Slot = YukariSlot(Address >> 2, " + Domain + ");\n"
                "    uint2 Mask = uint2(Slot == 0u, Slot == 1u);\n"
                "    " + Words + " = Mask ? Value : " + Words + ";\n"
                "    " + Dirty + " |= Mask;\n}\n";
            if (ReplaceAccess(Body, Name + ".Load(", Read + "("))
            {
                Helpers += "uint " + Read + "(uint Address)\n{\n"
                    "    uint Slot = YukariSlot(Address >> 2, " + Domain +
                    ");\n    return " + Dirty + "[Slot] ? " + Words +
                    "[Slot] : " + Name + ".Load(Address);\n}\n";
            }
            if (FindName(Body, Name) != std::string::npos)
            {
                return false;
            }
            for (std::string Channel : { ".x", ".y" })
            {
                Flush += "    if (" + Dirty + Channel + ")\n    {\n"
                    "        " + Name + ".Store(" + Domain + Channel +
                    " * 4u, " + Words + Channel + ");\n    }\n";
            }
        }
        return true;
    }

    // Reflect the invocation grid globally only when there is no shared
    // state or workgroup rendezvous. Otherwise fold each group separately.
    // Disjoint pairs can run in parallel if every mutable load and store
    // stays in its pair. The center of an odd domain runs only once.
    inline bool PairLanes(
        std::string& Source,
        VkPipeline_T& Pipeline,
        AtomicOrder const& Order,
        uint32_t Count)
    {
        std::string Main = "void comp_main()\n{\n";
        auto Begin = Source.find(Main);
        auto End = Source.find("\n}\n", Begin);
        if (Begin == std::string::npos || End == std::string::npos ||
            Pipeline.LocalSizeZ != 1 ||
            Pipeline.HalfPairs ||
            Pipeline.SampleCount ||
            Pipeline.ImageOutput ||
            Pipeline.ComputePush ||
            Pipeline.UniformCount)
        {
            return false;
        }
        for (uint32_t Index = 0; Index < Pipeline.WordImages; ++Index)
        {
            if (Pipeline.ImageTypes[Index] != VK_IMAGE_VIEW_TYPE_2D ||
                Yukari::TexelBytes(Pipeline.ImageFormats[Index]) != 4)
            {
                return false;
            }
        }
        auto Head = Source.substr(0, Begin);
        Begin += Main.size();
        auto Body = Source.substr(Begin, End - Begin);
        if (Head.find(".Store") != std::string::npos ||
            Head.find(".Load") != std::string::npos ||
            Body.find("YukariOutputMask") != std::string::npos ||
            FindName(Source, "YukariRejectJournal") != std::string::npos)
        {
            return false;
        }
        // Do not shadow a specialization constant or other shader object
        // when inserting the two logical invocations around the body.
        for (auto Name : { "Shape", "Lanes", "Width", "First", "Last",
            "Index", "Lane", "Position", "Pixel", "Other", "Worker",
            "Vertex", "Group", "Size", "Local", "YukariPhysicalGroup",
            "YukariPhysicalLane", "YukariLinear", "YukariLocal",
            "YukariPixels", "YukariConflict", "YukariSlot" })
        {
            if (FindName(Body, Name) != std::string::npos)
            {
                return false;
            }
        }
        std::string Declarations;
        std::string Shared = "groupshared ";
        for (auto At = Head.find(Shared); At != std::string::npos;
            At = Head.find(Shared))
        {
            auto Stop = Head.find(';', At);
            auto Start = At + Shared.size();
            if (Stop == std::string::npos ||
                !SharedLeaves(
                    Head,
                    Body,
                    Head.substr(Start, Stop - Start),
                    "",
                    Declarations))
            {
                return false;
            }
            Head.erase(At, Stop + 1 - At);
        }
        std::string Helpers = R"(
static uint3 YukariPhysicalGroup;
static uint YukariPhysicalLane;
static uint2 YukariLocal;
static uint2 YukariLinear;
static uint2 YukariPixels;
static bool YukariConflict = false;
uint YukariSlot(uint Index, uint2 Domain)
{
    if (Index != Domain.x && Index != Domain.y)
    {
        YukariConflict = true;
    }
    return Index == Domain.x ? 0u : 1u;
}
)";
        std::string Locals;
        std::string Flush;
        std::vector<std::string> Parts;
        if (!PairShared(Declarations, Body, Locals) ||
            !PairStorage(Body, Helpers, Flush, Count, Pipeline.WordImages) ||
            !Partition(Body, Parts, Order.Barriers) ||
            !Spill(Parts, Locals, "2"))
        {
            return false;
        }
        bool Global = Pipeline.GlobalId &&
            !Pipeline.GroupId &&
            !Order.Workgroup &&
            !Order.Barriers;
        auto Entry = Main + "    uint2 Shape = uint2(" +
            std::to_string(Pipeline.LocalSizeX) + "u, " +
            std::to_string(Pipeline.LocalSizeY) + "u);\n";
        Entry += R"(
    uint Lanes = Shape.x * Shape.y;
    uint Width = Shape.x * YukariCounts.x;
    uint3 First = YukariPhysicalGroup;
    uint Index = First.y * YukariCounts.x + First.x;
    uint Lane = YukariPhysicalLane;
    uint2 Position = First.xy * Shape + uint2(Lane % Shape.x, Lane / Shape.x);
    uint Pixel = Position.y * Width + Position.x;
    YukariLocal = uint2(Lane, Lanes - 1u - Lane);
)";
        Entry += Global ? R"(
    uint3 Last = YukariCounts - 1u - First;
    YukariPixels = uint2(Pixel, Width * Shape.y * YukariCounts.y - 1u - Pixel);
    YukariLinear = YukariPixels;
)" : R"(
    uint3 Last = First;
    uint2 Other = First.xy * Shape + Shape - 1u - Position % Shape;
    YukariPixels = uint2(Pixel, Other.y * Width + Other.x);
    YukariLinear = Index * Lanes + YukariLocal;
)";
        Entry += R"(
    if (YukariLinear.x > YukariLinear.y)
    {
        return;
    }
)";
        Entry += Locals;
        // Spill indexes private values by logical vertex. Only the two
        // workers need private storage; the shader still sees the real IDs.
        for (auto& Part : Parts)
        {
            ReplaceAccess(Part, "[Vertex]", "[Worker]");
            Entry += R"(
    {
        [unroll] for (uint Worker = 0u; Worker < 2u; ++Worker)
        {
            if (Worker == 0u || YukariLinear.x != YukariLinear.y)
            {
                uint Vertex = YukariLocal[Worker];
                uint3 Group = Worker == 0u ? First : Last;
)";
            Entry += LaneIds(Pipeline) + Part;
            Entry += "            }\n        }\n    }\n";
        }
        Entry += "    if (YukariConflict)\n    {\n"
            "        YukariRejectJournal();\n    }\n";
        Source = Head + Helpers + Entry + Flush + Source.substr(End);
        Pipeline.Ordered = true;
        Pipeline.CanStripe = false;
        return true;
    }
}
