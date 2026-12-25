#include "processes.h"

#include <algorithm>

namespace {

using PfnIsWow64Process2 = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);

PfnIsWow64Process2 GetIsWow64Process2() {
    static PfnIsWow64Process2 fn = []() {
        HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
        if (kernel32 == nullptr) {
            return static_cast<PfnIsWow64Process2>(nullptr);
        }
        return ProcAddressAs<PfnIsWow64Process2>(kernel32, "IsWow64Process2");
    }();
    return fn;
}

}

const wchar_t* ArchName(Arch arch) {
    switch (arch) {
        case Arch::X86: return L"x86";
        case Arch::X64: return L"x64";
        case Arch::Arm64: return L"arm64";
        default: return L"unknown";
    }
}

Arch GetProcessArch(HANDLE process) {
    if (PfnIsWow64Process2 isWow64Process2 = GetIsWow64Process2()) {
        USHORT processMachine = IMAGE_FILE_MACHINE_UNKNOWN;
        USHORT nativeMachine = IMAGE_FILE_MACHINE_UNKNOWN;
        if (isWow64Process2(process, &processMachine, &nativeMachine)) {
            const WORD machine = processMachine != IMAGE_FILE_MACHINE_UNKNOWN ? processMachine : nativeMachine;
            switch (machine) {
                case IMAGE_FILE_MACHINE_I386: return Arch::X86;
                case IMAGE_FILE_MACHINE_AMD64: return Arch::X64;
                case IMAGE_FILE_MACHINE_ARM64: return Arch::Arm64;
                default: return Arch::Unknown;
            }
        }
    }

    BOOL wow64 = FALSE;
    if (IsWow64Process(process, &wow64)) {
        if (wow64) {
            return Arch::X86;
        }
        return kInjectorIs64 ? Arch::X64 : Arch::X86;
    }
    return Arch::Unknown;
}

bool IsProcessElevated() {
    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken)) {
        return false;
    }
    UniqueHandle token(rawToken);
    TOKEN_ELEVATION elevation{};
    DWORD returned = 0;
    if (!GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &returned)) {
        return false;
    }
    return elevation.TokenIsElevated != 0;
}

bool EnumerateProcesses(std::vector<ProcessEntry>& out) {
    out.clear();
    UniqueHandle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snapshot) {
        return false;
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(snapshot.get(), &entry)) {
        return false;
    }
    do {
        if (entry.th32ProcessID == 0 || entry.th32ProcessID == 4) {
            continue;
        }
        ProcessEntry item;
        item.pid = entry.th32ProcessID;
        item.name = entry.szExeFile;
        HANDLE rawProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, item.pid);
        if (rawProcess != nullptr) {
            item.arch = GetProcessArch(rawProcess);
            CloseHandle(rawProcess);
        }
        out.push_back(std::move(item));
    } while (Process32NextW(snapshot.get(), &entry));

    std::sort(out.begin(), out.end(), [](const ProcessEntry& a, const ProcessEntry& b) {
        const int cmp = _wcsicmp(a.name.c_str(), b.name.c_str());
        return cmp != 0 ? cmp < 0 : a.pid < b.pid;
    });
    return true;
}

bool EnumerateModules(DWORD pid, std::vector<ModuleEntry>& out) {
    out.clear();
    UniqueHandle snapshot;
    for (int attempt = 0; attempt < 4 && !snapshot; ++attempt) {
        snapshot.reset(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid));
        if (!snapshot) {
            const DWORD error = GetLastError();
            if (error != ERROR_BAD_LENGTH) {
                break;
            }
            Sleep(10);
        }
    }
    if (!snapshot) {
        return false;
    }

    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Module32FirstW(snapshot.get(), &entry)) {
        return false;
    }
    do {
        ModuleEntry item;
        item.pid = pid;
        item.base = reinterpret_cast<uintptr_t>(entry.modBaseAddr);
        item.size = entry.modBaseSize;
        item.name = entry.szModule;
        item.path = entry.szExePath;
        out.push_back(std::move(item));
    } while (Module32NextW(snapshot.get(), &entry));
    return true;
}

bool EnumerateThreads(DWORD pid, std::vector<ThreadEntry>& out) {
    out.clear();
    UniqueHandle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
    if (!snapshot) {
        return false;
    }

    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (!Thread32First(snapshot.get(), &entry)) {
        return false;
    }
    do {
        if (entry.th32OwnerProcessID == pid) {
            ThreadEntry item;
            item.tid = entry.th32ThreadID;
            item.pid = pid;
            out.push_back(item);
        }
    } while (Thread32Next(snapshot.get(), &entry));

    std::sort(out.begin(), out.end(), [](const ThreadEntry& a, const ThreadEntry& b) {
        return a.tid < b.tid;
    });
    return true;
}

bool GetProcessImagePath(DWORD pid, std::wstring& path) {
    path.clear();
    UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process) {
        return false;
    }
    std::vector<wchar_t> buffer(32768, L'\0');
    DWORD size = static_cast<DWORD>(buffer.size());
    if (!QueryFullProcessImageNameW(process.get(), 0, buffer.data(), &size)) {
        return false;
    }
    path.assign(buffer.data(), size);
    return true;
}
