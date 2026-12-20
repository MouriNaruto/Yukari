/*
 * PROJECT:    Yukari
 * FILE:       CompilerLoader.h
 * PURPOSE:    Internal SM4 compiler entry points
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include <d3dcompiler.h>
#include <d3d11shader.h>

EXTERN_C HRESULT WINAPI YukariD3DCompile(
    _In_reads_bytes_(Length) LPCVOID Source,
    _In_ SIZE_T Length,
    _In_z_ LPCSTR Entry,
    _In_z_ LPCSTR Target,
    _In_ UINT Flags,
    _Out_ ID3DBlob** Code,
    _Out_opt_ ID3DBlob** Errors);

// Only use GetDesc, GetResourceBindingDesc and GetThreadGroupSize from
// the common ABI. The signature parameter descriptors changed after 43.
EXTERN_C HRESULT WINAPI YukariD3DReflect(
    _In_reads_bytes_(Length) LPCVOID Code,
    _In_ SIZE_T Length,
    _Out_ ID3D11ShaderReflection** Reflection);
