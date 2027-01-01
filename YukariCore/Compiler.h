/*
 * PROJECT:    Yukari
 * FILE:       Compiler.h
 * PURPOSE:    Backend selection of the shader compiler and reflection ABI
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include "YukariCore.h"
#include <d3dcompiler.h>

namespace Yukari
{
    // Only use the reflection methods shared with the current SDK interface.
    struct __declspec(uuid("0a233719-3960-4578-9d7c-203b8b1d9cc1"))
        ID3D11ShaderReflection43;

    struct CompilerModule
    {
        HMODULE ModuleHandle = nullptr;
        decltype(&::D3DCompile) Compile = nullptr;
        decltype(&::D3DReflect) Reflect = nullptr;
        IID ReflectionId = {};

        // Keep the first library providing both exports resident in the ICD.
        bool TryLoad(
            _In_ LPCWSTR Name,
            IID const& InterfaceId);
    };

    void SelectD3DCompiler(CompilerModule& Compiler);
}
