/*
 * PROJECT:    Yukari
 * FILE:       PhaseStorage.h
 * PURPOSE:    Publish disjoint workgroup words between SM4 passes
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "GroupPhases.h"

namespace Yukari::GroupPhases
{
    class PhaseStorage
    {
    private:
        struct Array
        {
            std::string Name;
            std::string Type;
            uint32_t First;
            uint32_t Count;
        };
        std::vector<Array> Arrays;
        uint32_t Used = 0;

        static bool Translate(std::string& Code, Array const& A, uint32_t Bit,
            uint32_t& Reads, uint32_t& Writes)
        {
            size_t At = 0;
            while ((At = FindName(Code, A.Name, At)) != std::string::npos)
            {
                auto Open = At + A.Name.size();
                auto End = Code.find_first_of("[];\n", Open + 1);
                if (Code[Open] != '[' || End >= Code.size() ||
                    Code[End] != ']')
                {
                    return false;
                }
                auto Index = Code.substr(Open + 1, End - Open - 1);
                auto Address = "YukariShared + " + std::to_string(A.First) +
                    "u + (uint(" + Index + ") % " + std::to_string(A.Count) +
                    "u)";
                std::string Access;
                if (!Code.compare(End + 1, 3, " = "))
                {
                    auto Begin = Code.rfind('\n', At);
                    if (Code.find_first_not_of(' ', Begin + 1) != At)
                    {
                        return false;
                    }
                    auto Value = End + 4;
                    End = Code.find_first_of(";\n", Value);
                    if (End >= Code.size() || Code[End] != ';')
                    {
                        return false;
                    }
                    Access = "YukariCheckpoint(" + Address + ", asuint(" +
                        Code.substr(Value, End - Value) + "));";
                    Writes |= Bit;
                }
                else
                {
                    Access = "as" + A.Type + "(YukariPrior(" + Address + "))";
                    Reads |= Bit;
                }
                Code.replace(At, End + 1 - At, Access);
                At += Access.size();
            }
            return FindName(Code, A.Name) == std::string::npos;
        }

    public:
        bool Declare(std::string const& Decl)
        {
            auto Space = Decl.find(' ');
            auto Left = Decl.find('[');
            if (Space >= Left || Left >= Decl.size() || Decl.back() != ']' ||
                this->Arrays.size() >= 32)
            {
                return false;
            }
            auto Type = Decl.substr(0, Space);
            auto Name = Decl.substr(Space + 1, Left - Space - 1);
            auto Length = Decl.substr(Left + 1, Decl.size() - Left - 2);
            if (!Identifier(Name) || Length.empty() || Length.size() > 5 ||
                Length.find_first_not_of("0123456789") != std::string::npos ||
                (Type != "float" && Type != "uint" && Type != "int"))
            {
                return false;
            }
            auto Size = ::strtoul(Length.data(), nullptr, 10);
            if (!Size || Size > SharedBytes / 4 - this->Used)
            {
                return false;
            }
            this->Arrays.push_back({ Name, Type, this->Used, Size });
            this->Used += Size;
            return true;
        }

        // Each invocation reads the preceding snapshot. Prove that no
        // path between two cuts both writes and reads a shared object.
        // A cut may be a barrier or a converged, scalar subgroup reduction.
        template<class List>
        bool Lower(List& Steps, uint32_t Words) const
        {
            if (Words != this->Used)
            {
                return false;
            }
            std::vector<uint32_t> Reads(Steps.size());
            std::vector<uint32_t> Writes(Steps.size());
            for (size_t I = 1; I < Steps.size(); ++I)
            {
                for (size_t K = 0; K < this->Arrays.size(); ++K)
                {
                    auto const& A = this->Arrays[K];
                    if (FindName(Steps[I].Test, A.Name) != std::string::npos ||
                        !Translate(Steps[I].Code, A, 1u << K, Reads[I],
                            Writes[I]))
                    {
                        return false;
                    }
                }
            }
            std::vector<size_t> Pending;
            for (size_t I = 1; I < Steps.size(); ++I)
            {
                if (Writes[I])
                {
                    Pending.push_back(I);
                }
            }
            while (!Pending.empty())
            {
                auto I = Pending.back();
                Pending.pop_back();
                if (Writes[I] & Reads[I])
                {
                    return false;
                }
                if (!Steps[I].Suspend)
                {
                    for (auto J : { Steps[I].Next, Steps[I].Other })
                    {
                        if (J && (Writes[I] & ~Writes[J]))
                        {
                            Writes[J] |= Writes[I];
                            Pending.push_back(J);
                        }
                    }
                }
            }
            return true;
        }
    };
}
