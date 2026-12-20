/*
 * PROJECT:    Yukari
 * FILE:       YukariCore.cpp
 * PURPOSE:    Shared DLL entry point and diagnostic output
 *
 * LICENSE:    The MIT License
 */

#include "YukariCore.h"
#include <cstdarg>
#include <cstdio>

namespace
{
    HINSTANCE g_Instance = nullptr;

    bool IsTracing()
    {
        wchar_t Value[2] = {};
        return ::GetEnvironmentVariableW(L"YUKARI_DEBUG", Value, 2) == 1 &&
            Value[0] == L'1';
    }
}

HINSTANCE Yukari::GetModuleInstance()
{
    return ::g_Instance;
}

void Yukari::Trace(
    char const* Format,
    ...)
{
    if (!::IsTracing())
    {
        return;
    }
    char Message[4096] = {};
    va_list Arguments;
    va_start(Arguments, Format);
    ::_vsnprintf_s(Message, _TRUNCATE, Format, Arguments);
    va_end(Arguments);
    ::fprintf(stderr, "[%s] %s\n", Backend.Name, Message);
}

void Yukari::TraceModule(
    char const* Stage,
    HMODULE Module)
{
    if (!Module || !::IsTracing())
    {
        return;
    }
    wchar_t Path[1024] = {};
    char Text[3072] = {};
    DWORD Length = ::GetModuleFileNameW(Module, Path, ARRAYSIZE(Path));
    if (Length && Length < ARRAYSIZE(Path) && ::WideCharToMultiByte(
            CP_UTF8,
            0,
            Path,
            -1,
            Text,
            sizeof(Text),
            nullptr,
            nullptr))
    {
        Trace("Module %s %s", Stage, Text);
    }
}

void Yukari::TraceModules(char const* Stage)
{
    if (::IsTracing())
    {
        TraceModule(Stage, ::GetModuleHandleW(nullptr));
        TraceModule(Stage, ::GetModuleHandleW(L"vulkan-1.dll"));
        TraceModule(Stage, GetModuleInstance());
    }
}

EXTERN_C BOOL WINAPI DllMain(
    _In_ HINSTANCE Instance,
    _In_ DWORD Reason,
    _In_opt_ LPVOID Reserved)
{
    UNREFERENCED_PARAMETER(Reserved);
    if (Reason == DLL_PROCESS_ATTACH)
    {
        ::g_Instance = Instance;
    }
    return TRUE;
}
