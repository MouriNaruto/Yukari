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
#include <cstring>
#include <io.h>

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

// The loader writes its prefix, message and newline separately. During
// concurrent discovery an ICD record can begin in the middle of any of
// those writes. Delimit both ends in one pipe write; do not relax the
// reader's requirements for complete, independently countable lines.
void Yukari::TraceIdentity(
    char const* Format,
    ...)
{
    if (!::IsTracing())
    {
        return;
    }
    char Line[4160] = {};
    auto Prefix = ::sprintf_s(Line, "\r\n[%s] ", Backend.Name);
    if (Prefix < 0 || Prefix > 60)
    {
        return;
    }
    va_list Arguments;
    va_start(Arguments, Format);
    ::_vsnprintf_s(Line + Prefix, 4096, _TRUNCATE, Format, Arguments);
    va_end(Arguments);
    int File = ::_fileno(stderr);
    if (File >= 0)
    {
        auto Pipe = reinterpret_cast<HANDLE>(::_get_osfhandle(File));
        if (::GetFileType(Pipe) == FILE_TYPE_PIPE)
        {
            auto Length = static_cast<DWORD>(::strlen(Line));
            Line[Length++] = '\r';
            Line[Length++] = '\n';
            DWORD Written = 0;
            ::WriteFile(Pipe, Line, Length, &Written, nullptr);
            return;
        }
    }
    ::fprintf(stderr, "%s\n", Line + 2);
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
        TraceIdentity("Module %s %s", Stage, Text);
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
