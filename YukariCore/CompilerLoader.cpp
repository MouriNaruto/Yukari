/*
 * PROJECT:    Yukari
 * FILE:       CompilerLoader.cpp
 * PURPOSE:    Load one resident compiler and its matching reflection API
 *
 * LICENSE:    The MIT License
 */

#include "YukariCore.h"
#include "CompilerLoader.h"
#include <Mile.Helpers.Base.h>
#include <cwchar>
#include <strsafe.h>

namespace
{
    struct CompilerModule
    {
        HMODULE ModuleHandle = nullptr;
        FARPROC CompileProcAddress = nullptr;
        FARPROC ReflectProcAddress = nullptr;
        IID ReflectionId = {};
    };

    static HMODULE LoadCompilerLibrary(
        _In_z_ LPCWSTR Name,
        _In_ bool System)
    {
        constexpr DWORD Capacity = 32767;
        std::unique_ptr<wchar_t[]> Path(new (std::nothrow) wchar_t[Capacity]);
        if (!Path)
        {
            return nullptr;
        }

        DWORD Offset = 0;
        if (System)
        {
            Offset = ::GetSystemDirectoryW(Path.get(), Capacity);
            if (!Offset || Offset >= Capacity - 1)
            {
                return nullptr;
            }
            Path[Offset++] = L'\\';
        }
        else
        {
            HINSTANCE Instance = Yukari::GetModuleInstance();
            if (!Instance)
            {
                return nullptr;
            }
            DWORD Length = ::GetModuleFileNameW(Instance, Path.get(), Capacity);
            if (!Length || Length >= Capacity)
            {
                return nullptr;
            }
            auto Separator = ::wcsrchr(Path.get(), L'\\');
            if (!Separator)
            {
                return nullptr;
            }
            Offset = static_cast<DWORD>(Separator + 1 - Path.get());
        }
        if (FAILED(::StringCchCopyW(Path.get() + Offset, Capacity - Offset,
            Name)))
        {
            return nullptr;
        }

        // Both candidates are absolute. Only dependencies use the search path.
        return ::MileLoadLibraryFromSystem32(Path.get());
    }

    static CompilerModule LoadCompilerModule(
        _In_z_ LPCWSTR Name,
        _In_ REFIID ReflectionId)
    {
        for (bool System : { true, false })
        {
            HMODULE ModuleHandle = ::LoadCompilerLibrary(Name, System);
            if (!ModuleHandle)
            {
                continue;
            }
            CompilerModule Result;
            Result.ModuleHandle = ModuleHandle;
            Result.CompileProcAddress = ::GetProcAddress(
                ModuleHandle,
                "D3DCompile");
            Result.ReflectProcAddress = ::GetProcAddress(
                ModuleHandle,
                "D3DReflect");
            if (Result.CompileProcAddress && Result.ReflectProcAddress)
            {
                Result.ReflectionId = ReflectionId;
                Yukari::TraceModule("compiler", ModuleHandle);
                return Result;
            }
            ::FreeLibrary(ModuleHandle);
        }
        return {};
    }

    static CompilerModule const& GetD3DCompilerModule()
    {
        // Publish both addresses together. Never switch compilers in response
        // to a shader diagnostic or a failed reflection.
        static CompilerModule const CachedResult = ([]() -> CompilerModule
        {
            CompilerModule Result = ::LoadCompilerModule(
                L"D3DCompiler_47.dll",
                __uuidof(ID3D11ShaderReflection));
#if defined(_M_IX86) || (defined(_M_X64) && !defined(_M_ARM64EC))
            if (!Result.ModuleHandle)
            {
                struct __declspec(uuid("0a233719-3960-4578-9d7c-203b8b1d9cc1"))
                    ID3D11ShaderReflection43;
                Result = ::LoadCompilerModule(
                    L"D3DCompiler_43.dll",
                    __uuidof(ID3D11ShaderReflection43));
            }
#endif
            return Result;
        }());
        return CachedResult;
    }
}

EXTERN_C HRESULT WINAPI YukariD3DCompile(
    _In_reads_bytes_(Length) LPCVOID Source,
    _In_ SIZE_T Length,
    _In_z_ LPCSTR Entry,
    _In_z_ LPCSTR Target,
    _In_ UINT Flags,
    _Out_ ID3DBlob** Code,
    _Out_opt_ ID3DBlob** Errors)
{
    using ProcType = decltype(&::D3DCompile);
    ProcType ProcAddress = reinterpret_cast<ProcType>(
        ::GetD3DCompilerModule().CompileProcAddress);
    if (ProcAddress)
    {
        return ProcAddress(
            Source,
            Length,
            nullptr,
            nullptr,
            nullptr,
            Entry,
            Target,
            Flags,
            0,
            Code,
            Errors);
    }

    *Code = nullptr;
    if (Errors)
    {
        *Errors = nullptr;
    }
    return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
}

EXTERN_C HRESULT WINAPI YukariD3DReflect(
    _In_reads_bytes_(Length) LPCVOID Code,
    _In_ SIZE_T Length,
    _Out_ ID3D11ShaderReflection** Reflection)
{
    CompilerModule const& Module = ::GetD3DCompilerModule();
    using ProcType = decltype(&::D3DReflect);
    ProcType ProcAddress = reinterpret_cast<ProcType>(Module.ReflectProcAddress);
    if (ProcAddress)
    {
        return ProcAddress(
            Code,
            Length,
            Module.ReflectionId,
            reinterpret_cast<void**>(Reflection));
    }

    *Reflection = nullptr;
    return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
}
