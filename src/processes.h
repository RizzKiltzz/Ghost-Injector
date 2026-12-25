#pragma once

#include "common.h"

enum class Arch { Unknown, X86, X64, Arm64 };

constexpr Arch kInjectorArch = kInjectorIs64 ? Arch::X64 : Arch::X86;

struct ProcessEntry {
    DWORD pid = 0;
    std::wstring name;
    Arch arch = Arch::Unknown;
};

struct ModuleEntry {
    DWORD pid = 0;
    uintptr_t base = 0;
    DWORD size = 0;
    std::wstring name;
    std::wstring path;
};

struct ThreadEntry {
    DWORD tid = 0;
    DWORD pid = 0;
};

const wchar_t* ArchName(Arch arch);
Arch GetProcessArch(HANDLE process);
bool IsProcessElevated();
bool EnumerateProcesses(std::vector<ProcessEntry>& out);
bool EnumerateModules(DWORD pid, std::vector<ModuleEntry>& out);
bool EnumerateThreads(DWORD pid, std::vector<ThreadEntry>& out);
bool GetProcessImagePath(DWORD pid, std::wstring& path);
