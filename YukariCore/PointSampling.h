/*
 * PROJECT:    Yukari
 * FILE:       PointSampling.h
 * PURPOSE:    Lower integer point sampling to typed SM4 loads
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "UniformAccess.h"
#include <cstdlib>

namespace Yukari
{
    class SampleCompiler : public UniformCompiler
    {
    private:
        using Type = spirv_cross::SPIRType;

        // Specialization operations are emitted outside functions. Match
        // the same RTZ and signed flush rules as the executable operation.
        std::string constant_op_expression(
            spirv_cross::SPIRConstantOp const& Operation) override
        {
            if (Operation.opcode != spv::OpQuantizeToF16 ||
                Operation.arguments.size() != 1)
            {
                return CompilerHLSL::constant_op_expression(Operation);
            }
            auto Bits = "asuint(" + this->to_expression(
                Operation.arguments.front()) + ")";
            auto Absolute = "(" + Bits + " & 0x7fffffffu)";
            return "asfloat((" + Bits + " & 0x80000000u) | (" +
                Absolute + " > 0x7f800000u ? " + Absolute + " : (" +
                Absolute + " > 0x477fe000u ? 0x7f800000u : (" +
                Absolute + " < 0x38800000u ? 0u : (" +
                Absolute + " & 0x7fffe000u)))))";
        }

        struct Texture
        {
            std::string Name;
            std::string Object;
            std::string Result;
            uint32_t Axes = 0;
            bool Array = false;
            bool Cube = false;
            bool CubeArray = false;
        };

        std::vector<Texture> m_Textures;

        void Track(spirv_cross::Resource const& Resource)
        {
            auto const& Data = this->get_type(Resource.type_id);
            auto const& Image = Data.image;
            auto Scalar = this->get_type(Image.type).basetype;
            if (Image.ms || Image.dim > spv::DimCube || !Data.array.empty() ||
                (Image.arrayed && Image.dim == spv::Dim3D) ||
                (Scalar != Type::Int && Scalar != Type::UInt))
            {
                return;
            }
            Texture Item;
            Item.Name = "YukariInteger" + std::to_string(Resource.id);
            Item.Result = Scalar == Type::Int ? "int4" : "uint4";
            Item.Cube = Image.dim == spv::DimCube;
            Item.CubeArray = Item.Cube && Image.arrayed;
            Item.Axes = Image.dim == spv::Dim1D ? 1u :
                Image.dim == spv::Dim3D ? 3u : 2u;
            Item.Array = Image.arrayed || Item.Cube;
            Item.Object = "Texture" + std::to_string(Item.Axes) +
                (Item.Array ? "DArray<" : "D<") + Item.Result + ">";
            this->set_name(Resource.id, Item.Name);
            this->m_Textures.push_back(Item);
        }

        static std::string Helper(
            Texture const& Item,
            std::string const& Method,
            bool Pixel)
        {
            auto N = Item.Axes;
            auto Width = N == 1 ? "" : std::to_string(N);
            auto Coordinates = Item.Array ? std::to_string(N + 1) : Width;
            auto Vector = "float" + (Item.Cube ? Coordinates : Width);
            auto Offset = "int" + Width;
            auto Name = Item.Name + Method;
            std::string Body = Item.Result + " " + Name + "(" + Item.Object +
                " Tex, uint Slot, float" + (Item.CubeArray ? "4 Q" :
                    Coordinates + " P") + ", ";
            bool Level = Method == "SampleLevel";
            bool Grad = Method == "SampleGrad";
            bool Bias = Method == "SampleBias";
            if (Level || Bias)
            {
                Body += "float Lod, ";
            }
            if (Grad)
            {
                Body += Vector + " Dx, " + Vector + " Dy, ";
            }
            Body += Offset + " Delta = 0)\n{\n"
                "    uint4 State = YukariPointStates[Slot];\n"
                "    uint Levels;\n    uint3 Size = 1u;\n";
            if (Item.CubeArray)
            {
                Body += "    float3 P = Q.xyz;\n";
            }
            std::string Args = "Size.x";
            if (N >= 2)
            {
                Args += ", Size.y";
            }
            if (N >= 3)
            {
                Args += ", Size.z";
            }
            if (Item.Array)
            {
                Body += "    uint Layers;\n";
                Args += ", Layers";
            }
            Args += ", Levels);\n";
            std::string Mask = N == 1 ? ".x" : N == 2 ? ".xy" : ".xyz";
            std::string Uv = Item.Array ? "P" + Mask : "P";
            Body += "    Tex.GetDimensions(0u, " + Args;
            if (Bias)
            {
                Body += "    State.y = asuint(clamp(asfloat(State.y) + Lod, "
                    "-15.99f, 15.99f));\n    Lod = 0.0f;\n";
            }
            else if (!Level)
            {
                Body += "    float Lod = 0.0f;\n";
            }
            bool Gradient = Grad || (Pixel && !Level);
            if (Gradient && !Grad)
            {
                auto Axis = Item.Cube ? "P" : Uv;
                Body += "    " + Vector + " Dx = ddx(" + Axis + ");\n"
                    "    " + Vector + " Dy = ddy(" + Axis + ");\n";
            }
            if (Item.Cube)
            {
                Body += "    uint Face = YukariFace(P);\n";
                if (Gradient)
                {
                    Body += "    Dx = YukariSlope(P, Dx, Face);\n"
                        "    Dy = YukariSlope(P, Dy, Face);\n";
                }
                Body += "    P = YukariPlane(P, Face);\n";
                if (Item.CubeArray)
                {
                    Body += "    Face += 6u * uint(clamp(floor(Q.w + 0.5f), "
                        "0.0f, float(Layers / 6u - 1u)));\n";
                }
                Body += "    P = float3(P.xy * (0.5f / P.z) + 0.5f, Face);\n"
                    "    State.x = 10u;\n";
            }
            if (Gradient)
            {
                auto Scale = Item.Cube ? ".xyz" : Mask;
                Body += "    Dx *= Size" + Scale + "; Dy *= Size" + Scale +
                    ";\n    float Rho = max(dot(Dx, Dx), dot(Dy, Dy));\n"
                    "    Lod += 0.5f * log2(max(Rho, 1e-30f));\n";
            }
            auto Scale = "Size" + Mask;
            if (N <= 2 && !Item.Array)
            {
                Scale = "((State.x & 512u) ? 1u : " + Scale + ")";
            }
            Body += "    uint Mip = YukariPointMip(State, Lod, Levels);\n"
                "    Tex.GetDimensions(Mip, " + Args +
                "    int3 Pos = 0;\n"
                "    Pos" + Mask + " = " + Offset + "(floor(" + Uv +
                " * " + Scale + ")) + Delta;\n"
                "    bool Border = false;\n";
            for (uint32_t K = 0; K < N; ++K)
            {
                std::string Axis(1, "xyz"[K]);
                auto Shift = std::to_string(2 * K);
                auto Mirror = std::to_string(1u << (10 + K));
                Body += "    if ((State.x & " + Mirror + "u) && Pos." + Axis +
                    " < 0) Pos." + Axis + " = ~Pos." + Axis + ";\n";
                Body += "    Pos." + Axis + " = YukariPointAxis(Pos." + Axis +
                    ", Size." + Axis + ", State.x >> " + Shift +
                    "u, Border);\n";
            }
            Body += "    if (Border) return YukariPointBorder(State.x);\n";
            if (Item.Array)
            {
                std::string Layer(1, "xyz"[N]);
                Body += "    int Layer = int(clamp(floor(P." + Layer +
                    " + 0.5f), 0.0f, Layers - 1u));\n";
            }
            Body += "    return Tex.Load(int" +
                std::to_string(N + Item.Array + 1) + "(Pos" + Mask +
                (Item.Array ? ", Layer" : "") + ", Mip));\n}\n";
            return Body;
        }

        static bool Lower(
            Texture const& Item,
            std::string& Source,
            std::string& Helpers,
            uint32_t& Mask,
            bool Pixel)
        {
            if (Item.Cube)
            {
                auto Object = (Item.CubeArray ? "TextureCubeArray<" :
                    "TextureCube<") + Item.Result + ">";
                auto At = Source.find(Object + " " + Item.Name + " : ");
                if (At == std::string::npos)
                {
                    return false;
                }
                Source.replace(At, Object.size(), Item.Object);
                // The integer SRV has six array slices per Vulkan cube.
                // Retain the cube query's result width and logical count.
                std::string Query = "spvTextureSize(" + Item.Name + ", ";
                auto Call = Source.find(Query);
                if (Call != std::string::npos)
                {
                    auto Function = Item.Name + "Size";
                    do
                    {
                        Source.replace(Call, sizeof("spvTextureSize") - 1,
                            Function);
                        Call = Source.find(Query, Call + Function.size());
                    } while (Call != std::string::npos);
                    std::string TypeName = Item.CubeArray ? "uint3" : "uint2";
                    Source.insert(0, TypeName + " " + Function + "(" +
                        Item.Object + " Tex, uint Level, out uint Levels)\n"
                        "{\n    uint Width, Height, Slices;\n"
                        "    Tex.GetDimensions(Level, Width, Height, Slices, "
                        "Levels);\n    return " + TypeName + "(Width, Height" +
                        (Item.CubeArray ? ", Slices / 6u" : "") + ");\n}\n");
                }
            }
            auto Prefix = Item.Name + ".Sample";
            auto Start = Source.find(Prefix);
            if (Start == std::string::npos)
            {
                return true;
            }
            if (Source.find(Item.Object + " " + Item.Name + " : register(t") ==
                std::string::npos)
            {
                return false;
            }
            while (Start != std::string::npos)
            {
                auto Left = Start + Item.Name.size() + 1;
                auto Open = Source.find('(', Left);
                auto End = Source.find(',', Open);
                if (End == std::string::npos)
                {
                    return false;
                }
                auto Method = Source.substr(Left, Open - Left);
                if (Method != "Sample" && Method != "SampleLevel" &&
                    Method != "SampleBias" && Method != "SampleGrad")
                {
                    return false;
                }
                auto State = Source.substr(Open + 1, End - Open - 1);
                auto Decl = "SamplerState " + State + " : register(s";
                auto At = Source.find(Decl);
                if (At == std::string::npos)
                {
                    return false;
                }
                At += Decl.size();
                auto First = Source.c_str() + At;
                char* Last = nullptr;
                auto Slot = ::strtoul(First, &Last, 10);
                if (Last == First || *Last != ')' || Slot >= SamplerSlots)
                {
                    return false;
                }
                Mask |= 1u << Slot;
                auto Call = Item.Name + Method + "(";
                if (Helpers.find(Call) == std::string::npos)
                {
                    Helpers += Helper(Item, Method, Pixel);
                }
                Source.replace(Start, End - Start, Call + Item.Name + ", " +
                    std::to_string(Slot) + "u");
                Start = Source.find(Prefix, Start + Call.size());
            }
            return true;
        }

    public:
        using UniformCompiler::UniformCompiler;

        void PinShadow(uint32_t Id)
        {
            this->set_name(Id, "YukariDref" + std::to_string(Id));
            this->forced_temporaries.insert(Id);
        }

        // Use the same sanitized identifiers and implicit member locations
        // as the HLSL interface emitted by Cross.
        std::string InterfaceName(uint32_t Id) const
        {
            return this->to_name(Id);
        }

        std::string MemberName(spirv_cross::SPIRType const& Block,
            uint32_t Index)
        {
            return this->to_member_name(Block, Index);
        }

        uint32_t MemberLocation(uint32_t Id, uint32_t Index) const
        {
            return this->get_declared_member_location(
                this->get<spirv_cross::SPIRVariable>(Id), Index, false);
        }

        // Only the transient sampled-image expression needs to pass Cross's
        // float sampling check. Keep the actual image, pointer, SRV and
        // result integer typed. Replace the sampling operation before FXC.
        bool Translate(
            spirv_cross::ShaderResources const& Resources,
            VkPipeline_T& Pipeline,
            std::string& Source)
        {
            for (auto List : { &Resources.sampled_images,
                &Resources.separate_images })
            {
                for (auto const& Resource : *List)
                {
                    this->Track(Resource);
                }
            }
            if (this->m_Textures.empty())
            {
                return this->CompileSource(Source);
            }
            uint32_t Float = 0;
            this->ir.for_each_typed_id<Type>([&](uint32_t Id, Type& Data)
            {
                if (Data.basetype == Type::Float && Data.width == 32 &&
                    !Data.pointer && Data.array.empty() && Data.vecsize == 1 &&
                    Data.columns == 1)
                {
                    Float = Id;
                }
            });
            this->ir.for_each_typed_id<Type>([&](uint32_t, Type& Data)
            {
                if (Float && Data.basetype == Type::SampledImage &&
                    !Data.pointer && !Data.image.ms &&
                    Data.image.dim <= spv::DimCube)
                {
                    auto Scalar = this->get_type(Data.image.type).basetype;
                    if (Scalar == Type::Int || Scalar == Type::UInt)
                    {
                        Data.image.type = Float;
                    }
                }
            });
            if (!this->CompileSource(Source))
            {
                return false;
            }
            bool Pixel = this->get_execution_model() ==
                spv::ExecutionModelFragment;
            std::string Helpers;
            uint32_t Mask = 0;
            for (auto const& Item : this->m_Textures)
            {
                if (!Lower(Item, Source, Helpers, Mask, Pixel))
                {
                    Trace("Unsupported integer sampling operation");
                    return false;
                }
            }
            if (Mask)
            {
                Pipeline.PointMask |= Mask;
                Source.insert(0, "Buffer<uint4> YukariPointStates "
                    ": register(t" + std::to_string(PointSlot) + R"();
uint YukariFace(float3 P)
{
    float3 A = abs(P);
    if (A.z >= A.y && A.z >= A.x) return P.z < 0.0f ? 5u : 4u;
    if (A.y >= A.x) return P.y < 0.0f ? 3u : 2u;
    return P.x < 0.0f ? 1u : 0u;
}
float3 YukariPlane(float3 P, uint Face)
{
    float Sign = (Face & 1u) ? -1.0f : 1.0f;
    if (Face < 2u) return float3(-Sign * P.z, -P.y, Sign * P.x);
    if (Face < 4u) return float3(P.x, Sign * P.z, Sign * P.y);
    return float3(Sign * P.x, -P.y, Sign * P.z);
}
float3 YukariSlope(float3 P, float3 D, uint Face)
{
    float3 Base = YukariPlane(P, Face);
    float3 Diff = YukariPlane(D, Face);
    float2 V = (Diff.xy - Base.xy * (Diff.z / Base.z)) * (0.5f / Base.z);
    return float3(V, 0.0f);
}
uint YukariPointMip(uint4 State, float Lod, uint Levels)
{
    float Clamped = clamp(Lod + asfloat(State.y), asfloat(State.z),
        asfloat(State.w));
    return uint(clamp(ceil(Clamped - 0.5f), 0.0f, Levels - 1u));
}
int YukariPointAxis(int I, uint Size, uint Modes, inout bool Border)
{
    uint Mode = Modes & 3u;
    if (Mode >= 2u)
    {
        Border = Border || (Mode == 3u && uint(I) >= Size);
        return clamp(I, 0, int(Size) - 1);
    }
    uint Period = Size << Mode;
    uint U = uint(I < 0 ? ~I : I) % Period;
    if (I < 0) U = Period - 1u - U;
    return int(U < Size ? U : Period - 1u - U);
}
int4 YukariPointBorder(uint Modes)
{
    uint Color = (Modes >> 6u) & 7u;
    return Color >= 4u ? int4(1, 1, 1, 1) : int4(0, 0, 0, Color >= 2u);
}
)" + Helpers);
                Trace("SM4 integer point sampling mask=0x%X", Mask);
            }
            return true;
        }
    };
}
