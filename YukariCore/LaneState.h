/*
 * PROJECT:    Yukari
 * FILE:       LaneState.h
 * PURPOSE:    Typed private values live across logical SM4 lane switches
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "GroupPhases.h"
#include <unordered_set>

namespace Yukari::GroupPhases
{
    // Each dynamically indexed array costs a full SM4 register per element.
    // Allocate disjoint components of a like-typed vector, without converting
    // values or changing the point at which the initializer executes.
    class LaneState
    {
    private:
        struct Row
        {
            std::string Type;
            std::string Variable;
            size_t Used = 0;
        };

        struct SavedValue
        {
            std::string Type;
            std::string Field;
            std::vector<bool> Live;
        };

        std::vector<SavedValue> m_Saved;
        std::vector<Row> Rows;
        std::string Reload;
        std::string Writeback;
        std::unordered_set<std::string> Names;
        std::string Qualifier;
        std::string Type;
        std::string Base;
        std::string Array;
        std::string Slot;
        bool m_IsStructure = false;
        size_t Width = 0;
        size_t Values = 0;
        size_t Scratch = 0;

        std::string Reserve(std::string& Locals, std::string const& Dims,
            size_t Length, bool Cache)
        {
            auto Key = this->Qualifier + this->Base;
            size_t I = 0;
            while (I < this->Rows.size() && (this->Rows[I].Type != Key ||
                this->Rows[I].Used + Length > 4))
            {
                ++I;
            }
            if (I == this->Rows.size())
            {
                auto Id = "YukariLaneRow" + std::to_string(I);
                this->Rows.push_back({ Key, Id });
                Locals += Key + "4 " + Id + Dims + " = (" + this->Base +
                    "4" + Dims + ")0;\n";
            }
            auto& R = this->Rows[I];
            auto Field = R.Variable + (Cache ? "Active." : "[Vertex].") +
                std::string("xyzw").substr(R.Used, Length);
            R.Used += Length;
            return Field;
        }

        // An array of scalars would normally occupy a full SM4 register
        // per element per invocation. Transfer four elements at a time to
        // a small lane-local array. Keep dynamic subscripts in that array,
        // not in the component of an indexable temporary l-value.
        bool CacheArray(std::string& Locals, std::string const& Dims)
        {
            if (this->Width != 1 || this->Array.size() < 3 ||
                this->Array.front() != '[' || this->Array.back() != ']')
            {
                return false;
            }
            auto Count = this->Array.substr(1, this->Array.size() - 2);
            if (Count.empty() || Count.size() > 2 ||
                Count.find_first_not_of("0123456789") != std::string::npos)
            {
                return false;
            }
            auto Size = std::stoul(Count);
            if (!Size || Size > 32)
            {
                return false;
            }
            auto Prefix = this->Qualifier + this->Base;
            this->Slot = "YukariActive" + this->Name;
            this->Reload += Prefix + " " + this->Slot + this->Array +
                " = { ";
            for (size_t I = 0; I < Size; ++I)
            {
                if (I)
                {
                    this->Reload += ", ";
                }
                auto Part = this->Reserve(Locals, Dims, 1, true);
                this->Reload += Part;
                this->Writeback += Part + " = " + this->Slot + "[" +
                    std::to_string(I) + "];\n";
            }
            this->Reload += " };\n";
            return true;
        }

    public:
        std::string Name;

        bool Parse(
            std::string const& Code,
            size_t At,
            size_t End,
            std::string const* Declarations = nullptr)
        {
            this->Qualifier = Code.compare(At, 8, "precise ") ? "" :
                "precise ";
            At += this->Qualifier.size();
            auto Space = Code.find(' ', At);
            auto Equal = Code.find(" = ", At);
            if (Equal >= End || Space >= Equal || Space == At)
            {
                return false;
            }
            this->Base = this->Type = Code.substr(At, Space - At);
            this->Width = 1;
            if (this->Base.back() >= '2' && this->Base.back() <= '4')
            {
                this->Width = this->Base.back() - '0';
                this->Base.pop_back();
            }
            this->m_IsStructure = this->Base != "uint" &&
                this->Base != "int" &&
                this->Base != "float" &&
                this->Base != "bool";
            if (this->m_IsStructure && (!Declarations ||
                !Identifier(this->Type) ||
                Declarations->find("struct " + this->Type + "\n{\n") ==
                    std::string::npos))
            {
                return false;
            }
            auto Decl = Code.substr(Space + 1, Equal - Space - 1);
            this->Name = Decl.substr(0, Decl.find('['));
            this->Array = Decl.substr(this->Name.size());
            return Identifier(this->Name);
        }

        // A member or swizzle is not a use of a local with the same name.
        // Apply the same rule to liveness and to every rewritten reference.
        size_t FindReference(
            std::string const& Code,
            size_t At = 0) const
        {
            At = FindName(Code, this->Name, At);
            while (At != std::string::npos && At && Code[At - 1] == '.')
            {
                At = FindName(Code, this->Name, At + this->Name.size());
            }
            return At;
        }

        bool Move(
            std::string& Code,
            size_t& At,
            std::string& Locals,
            std::string const& Threads,
            bool Persistent,
            bool Cache = false,
            std::vector<bool> const* Live = nullptr)
        {
            if (!this->Names.insert(this->Name).second ||
                this->FindReference(Locals) != std::string::npos)
            {
                return false;
            }
            auto Prefix = this->Qualifier + this->Type + " ";
            auto Dims = Persistent && Threads != "1" ? "[" + Threads + "]" :
                "";
            this->Scratch += !Persistent;
            if (Dims.empty() || this->m_IsStructure || !this->Array.empty())
            {
                if (Dims.empty() ||
                    this->m_IsStructure ||
                    !Cache ||
                    !this->CacheArray(Locals, Dims))
                {
                    Locals += Prefix + this->Name + Dims + this->Array +
                        " = (" + this->Type + Dims + this->Array + ")0;\n";
                    this->Slot = this->Name +
                        (Dims.empty() ? "" : "[Vertex]");
                }
            }
            else
            {
                // A cached field may be reused only when both values have
                // disjoint lifetimes, including the entire defining step.
                this->Slot.clear();
                if (Live)
                {
                    for (auto& Item : this->m_Saved)
                    {
                        if (Item.Type != Prefix)
                        {
                            continue;
                        }
                        size_t I = 0;
                        while (I < Live->size() &&
                            !(Item.Live[I] && (*Live)[I]))
                        {
                            ++I;
                        }
                        if (I == Live->size())
                        {
                            for (size_t K = 0; K < I; ++K)
                            {
                                Item.Live[K] = Item.Live[K] || (*Live)[K];
                            }
                            this->Slot = Item.Field;
                            break;
                        }
                    }
                }
                if (this->Slot.empty())
                {
                    this->Slot = this->Reserve(
                        Locals,
                        Dims,
                        this->Width,
                        Cache);
                    if (Live)
                    {
                        this->m_Saved.emplace_back();
                        auto& Item = this->m_Saved.back();
                        Item.Type = Prefix;
                        Item.Field = this->Slot;
                        Item.Live = *Live;
                    }
                }
                ++this->Values;
            }
            if (this->Array.empty() && !this->m_IsStructure)
            {
                Code.erase(At, Prefix.size());
            }
            else
            {
                // A brace initializer must remain part of a declaration.
                auto Temp = "YukariInitial" + this->Name;
                Code.replace(At + Prefix.size(), this->Name.size(), Temp);
                At = Code.find('\n', At) + 1;
                Code.insert(At, this->Name + " = " + Temp + ";\n");
            }
            return true;
        }

        void Redirect(
            std::string& Code,
            size_t At = 0) const
        {
            while ((At = this->FindReference(Code, At)) != std::string::npos)
            {
                Code.replace(At, this->Name.size(), this->Slot);
                At += this->Slot.size();
            }
        }

        std::string SpareWord() const
        {
            for (auto const& R : this->Rows)
            {
                if (R.Type == "uint" && R.Used < 4)
                {
                    return R.Variable + "[Vertex]." + "xyzw"[R.Used];
                }
            }
            return {};
        }

        // The scheduler does not change lanes inside the inner PC loop.
        // Keep its state in ordinary typed registers, touching an indexable
        // bank just once on entry and once on suspension of each lane.
        void Cache(std::string& Load, std::string& Save) const
        {
            Save += this->Writeback;
            for (auto const& R : this->Rows)
            {
                auto Active = R.Variable + "Active";
                auto Element = R.Variable + "[Vertex]";
                Load += R.Type + "4 " + Active + " = " + Element + ";\n";
                Save += Element + " = " + Active + ";\n";
            }
            Load += this->Reload;
        }

        // Structure of arrays: one consecutive word per hardware lane.
        // The first planes hold the continuation PC and reduction operand.
        bool Checkpoint(std::string& Load, std::string& Save,
            VkPipeline_T& Pipeline) const
        {
            uint32_t Word = 2;
            std::string Stores;
            for (auto const& R : this->Rows)
            {
                if (R.Type != "uint" && R.Type != "int" && R.Type != "float")
                {
                    return false;
                }
                auto Active = R.Variable + "Active";
                Load += R.Type + "4 " + Active + " = 0;\n";
                for (uint32_t I = 0; I < R.Used; ++I)
                {
                    auto Field = Active + "." + "xyzw"[I];
                    auto Address = "YukariLaneId + " + std::to_string(Word++) +
                        "u * YukariStride";
                    Load += Field + " = as" + R.Type + "(YukariPrior(" +
                        Address + "));\n";
                    // The destination retains its previous contents. Test
                    // exact bits, so signed zero and NaN payload changes
                    // still publish, without re-emitting every live word.
                    Stores += "if (YukariPrior(" + Address + ") != asuint(" +
                        Field + ")) YukariCheckpoint(" + Address +
                        ", asuint(" + Field + "));\n";
                }
            }
            Load += this->Reload;
            Save += this->Writeback + Stores;
            Pipeline.PrivateWords = Word;
            return true;
        }

        // A literal limit can make FXC unroll the entire lane traversal
        // (e.g. to eliminate zero-trip prefix scans in the first lane).
        // Use the actual number of slots, not necessarily the group size.
        static std::string SweepLoop(VkPipeline_T& Pipeline, uint32_t Slots)
        {
            Pipeline.BufferInfo = true;
            Pipeline.Scalars.Words[28] = 0;
            Pipeline.Scalars.Words[29] = Slots;
            return "[loop] for (uint Vertex = YukariSpecBits[7].x; "
                "Vertex < YukariSpecBits[7].y; ++Vertex)\n{\n";
        }

        // FXC expands an aggregate zero into a long sequence of individual
        // writes. Clear large one-dimensional banks in place instead. Only
        // touch the exact zero form emitted for the scheduler's local rows.
        static void ClearRows(std::string& Source, VkPipeline_T& Pipeline)
        {
            auto At = Source.find("void comp_main()");
            auto End = Source.find("\n[numthreads(", At);
            uint32_t Rows = 0;
            auto Lanes = Pipeline.LocalSizeX * Pipeline.LocalSizeY *
                Pipeline.LocalSizeZ;
            while (At < End && At < Source.size())
            {
                auto Start = At;
                At = Source.find('\n', At);
                if (At == std::string::npos)
                {
                    break;
                }
                auto Line = Source.substr(Start, At++ - Start);
                auto Left = Line.find('[');
                auto Space = Line.find(' ');
                auto Right = Line.find(']');
                if (Space >= Left || Right >= Line.size() || Left >= Right ||
                    Right - Left < 4 || Right - Left > 5)
                {
                    continue;
                }
                auto Type = Line.substr(0, Space);
                auto Name = Line.substr(Space + 1, Left - Space - 1);
                auto Dims = Line.substr(Left, Right - Left + 1);
                auto Count = Dims.substr(1, Dims.size() - 2);
                if (!Identifier(Name) || !Identifier(Type) ||
                    Count.find_first_not_of("0123456789") !=
                        std::string::npos ||
                    Line.substr(Right + 1) != " = (" + Type + Dims + ")0;")
                {
                    continue;
                }
                auto Size = std::stoul(Count);
                if (Size != Lanes && Size != Pipeline.SharedRows)
                {
                    continue;
                }
                std::string Bound = Size == Lanes ? "YukariSpecBits[7].z" :
                    "YukariSpecBits[7].w";
                std::string Loop = Line.substr(0, Right + 1) + ";\n{\n"
                    "[loop] for (uint YukariRow = 0u; YukariRow < " + Bound +
                    "; ++YukariRow) " + Name + "[YukariRow] = (" + Type +
                    ")0;\n}\n";
                Source.replace(Start, At - Start, Loop);
                End += Loop.size() - (At - Start);
                At = Start + Loop.size();
                Rows += Size;
            }
            if (Rows)
            {
                // The last scalar row precedes the image dimensions. Its
                // first two words are reserved for the lane sweep.
                Pipeline.BufferInfo = true;
                Pipeline.Scalars.Words[30] = Lanes;
                Pipeline.Scalars.Words[31] = Pipeline.SharedRows;
                Trace("SM4 indexed initialization rows=%u", Rows);
            }
        }

        void Report(std::string const& Threads) const
        {
            if (!this->Names.empty())
            {
                Trace("SM4 private values=%zu packedRows=%zu scratch=%zu "
                    "lanes=%s", this->Values, this->Rows.size(), this->Scratch,
                    Threads.c_str());
            }
        }
    };
}
