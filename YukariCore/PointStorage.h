/*
 * PROJECT:    Yukari
 * FILE:       PointStorage.h
 * PURPOSE:    Move independent point output between textures and buffers
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "ComputeInputs.h"
#include "Graphics.h"
#include <cstdio>

namespace Yukari::Points
{
    template<typename Api>
    HRESULT Constants(
        typename Api::Device* Device,
        ComputeConstants& Cached,
        UINT Bytes,
        ComPtr<typename Api::Buffer>& Buffer)
    {
        if (Cached.Resource)
        {
            Buffer = static_cast<typename Api::Buffer*>(Cached.Resource.Get());
            return S_OK;
        }
        typename Api::BufferDesc Info = {};
        Info.ByteWidth = Bytes;
        Info.BindFlags = Api::Constant;
        auto Status = Device->CreateBuffer(&Info, nullptr, &Buffer);
        if (SUCCEEDED(Status))
        {
            Cached.Resource = Buffer;
        }
        return Status;
    }

    // D3D10 cannot copy a texture into a buffer. Rasterize the original
    // words before a partial write, then use a vertex-only stream to pack
    // the complete result back into a buffer, including untouched lanes.
    template<typename Api>
    VkResult TransferProgram(
        NativeDevice const& Native,
        typename Api::Device* Device,
        UINT Lanes,
        bool Seed)
    {
        auto& Workspace = Native.Workspace;
        auto Index = Lanes / 2;
        auto& Program = Seed ? Workspace.Seed[Index] : Workspace.Collect[Index];
        if (Program)
        {
            return VK_SUCCESS;
        }
        static_assert(PointExtent == 8192);
        static_assert(ResidentInputBytes >= 4 * PointExtent);
        constexpr char Triangle[] = R"(
float4 main(uint Vertex : SV_VertexID) : SV_Position
{
    float2 Corner = float2((Vertex << 1u) & 2u, Vertex & 2u);
    return float4(Corner * float2(2, -2) + float2(-1, 1), 0, 1);
}
)";
        constexpr char Initialize[] = R"(
Buffer<uint> Words : register(t0);
uint main(float4 Position : SV_Position) : SV_Target
{
    uint Id = uint(Position.y) * 8192u + uint(Position.x);
    uint Shift = (Id % LANES) * (32u / LANES);
    return (Words[Id / LANES] >> Shift) & (0xffffffffu >>
        (32u - 32u / LANES));
}
)";
        constexpr char Pack[] = R"(
Texture2D<uint> Elements : register(t0);
uint4 main(uint Id : SV_VertexID) : TEXCOORD0
{
    uint4 Words = 0u;
    [unroll]
    for (uint I = 0; I < 4u; ++I)
    {
        [unroll]
        for (uint K = 0; K < LANES; ++K)
        {
            uint At = (4u * Id + I) * LANES + K;
            uint Bits = Elements.Load(int3(At % 8192u, At / 8192u, 0));
            Words[I] |= Bits << (K * (32u / LANES));
        }
    }
    return Words;
}
)";
        char Source[1024];
        auto Length = ::sprintf_s(Source, "#define LANES %uu\n%s", Lanes,
            Seed ? Initialize : Pack);
        if (Length < 0)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        ComPtr<ID3DBlob> Code;
        if (Seed && !Workspace.Triangle)
        {
            auto Status = CompileGraphicsShader(
                Native,
                VK_SHADER_STAGE_VERTEX_BIT,
                Triangle,
                sizeof(Triangle) - 1,
                Code);
            if (Status != VK_SUCCESS)
            {
                return Status;
            }
            ComPtr<typename Api::Vertex> Vertex;
            if (FAILED(Api::CreateVertex(Device, Code.Get(), &Vertex)))
            {
                return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
            Workspace.Triangle = Vertex;
            Code.Reset();
        }
        auto Stage = Seed ? VK_SHADER_STAGE_FRAGMENT_BIT :
            VK_SHADER_STAGE_VERTEX_BIT;
        auto Status = CompileGraphicsShader(
            Native,
            Stage,
            Source,
            Length,
            Code);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        if (Seed)
        {
            ComPtr<typename Api::Pixel> Pixel;
            if (FAILED(Api::CreatePixel(Device, Code.Get(), &Pixel)))
            {
                return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
            Program = Pixel;
            Trace("Point seed shader lanes=%u", Lanes);
            return VK_SUCCESS;
        }
        ComPtr<typename Api::Vertex> Shader;
        ComPtr<typename Api::Geometry> Stream;
        if (FAILED(Api::CreateVertex(Device, Code.Get(), &Shader)) ||
            FAILED(Api::CreateStream(Device, Code.Get(), &Stream)))
        {
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        Workspace.Stream[Index] = Stream;
        Program = Shader;
        return VK_SUCCESS;
    }

    template<typename Api>
    VkResult InitializeTarget(
        NativeDevice const& Native,
        typename Api::Device* Device,
        typename Api::Context* Context,
        UINT Lanes,
        UINT Width,
        UINT Height,
        StorageSpan const& Output,
        typename Api::Target* Target)
    {
        auto Status = TransferProgram<Api>(Native, Device, Lanes, true);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        ComPtr<typename Api::View> View;
        Status = CreateInputPage<Api>(Device, Context, Output, false, View);
        if (Status != VK_SUCCESS)
        {
            return Status;
        }
        // The SRV ends at the last original word. Padding in the final
        // row is never packed into the destination buffer.
        auto& Workspace = Native.Workspace;
        Api::Viewport(Context, Width, Height);
        Context->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        Api::Bind(
            Context,
            Workspace.Triangle.Get(),
            nullptr,
            Workspace.Seed[Lanes / 2].Get());
        Context->PSSetShaderResources(0, 1, View.GetAddressOf());
        Context->OMSetRenderTargets(1, &Target, nullptr);
        Context->Draw(3, 0);
        // The point draw replaces the shaders and viewport immediately.
        // Release the seed view and the target before updating its flag.
        typename Api::View* Empty = nullptr;
        Context->PSSetShaderResources(0, 1, &Empty);
        Context->OMSetRenderTargets(0, nullptr, nullptr);
        return VK_SUCCESS;
    }

    template<typename Api>
    void CollectTarget(
        NativeDevice const& Native,
        typename Api::Context* Context,
        UINT Lanes,
        typename Api::View* Read,
        typename Api::Buffer* Stream,
        OutputWindow const& Window)
    {
        auto& Workspace = Native.Workspace;
        auto Index = Lanes / 2;
        UINT Offset = 0;
        Context->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
        Api::Bind(Context, Workspace.Collect[Index].Get(),
            Workspace.Stream[Index].Get(), nullptr);
        Context->VSSetShaderResources(0, 1, &Read);
        Context->SOSetTargets(1, &Stream, &Offset);
        Context->Draw(Window.Payload.Bytes / 16, 0);
        Context->ClearState();
        Window.Result->Resource = Stream;
        Trace("Point stream lanes=%u bytes=%u", Lanes, Window.Payload.Bytes);
    }
}
