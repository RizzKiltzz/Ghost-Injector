#include "target_process.h"

#include <cstdlib>

namespace {

constexpr DWORD kWaitTimeoutMs = 15000;
constexpr DWORD kMaxExportCount = 200000;

std::wstring NormalizeModuleName(const std::wstring& name) {
    std::wstring lower = ToLower(name);
    if (lower.find(L'.') == std::wstring::npos) {
        lower += L".dll";
    }
    return lower;
}

}

TargetProcess::~TargetProcess() {
    Close();
}

void TargetProcess::Close() {
    if (handle_ != nullptr) {
        CloseHandle(handle_);
        handle_ = nullptr;
    }
    pid_ = 0;
    arch_ = Arch::Unknown;
    imageName_.clear();
}

bool TargetProcess::Open(DWORD pid, std::wstring& err) {
    Close();
    if (pid == 0) {
        err = L"PID 0 is not a valid target.";
        return false;
    }

    const DWORD access = PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ |
                         PROCESS_QUERY_INFORMATION | SYNCHRONIZE;
    HANDLE rawProcess = OpenProcess(access, FALSE, pid);
    if (rawProcess == nullptr) {
        const DWORD error = GetLastError();
        if (error == ERROR_ACCESS_DENIED) {
            err = L"Access denied opening process " + std::to_wstring(pid) +
                  L". If the target runs elevated or is protected, restart Ghost as administrator.";
        } else if (error == ERROR_INVALID_PARAMETER) {
            err = L"Process " + std::to_wstring(pid) + L" does not exist.";
        } else {
            err = L"OpenProcess(" + std::to_wstring(pid) + L") failed: " + FormatWin32Error(error);
        }
        return false;
    }

    handle_ = rawProcess;
    pid_ = pid;
    arch_ = GetProcessArch(handle_);
    const Arch expected = kInjectorIs64 ? Arch::X64 : Arch::X86;
    if (arch_ == Arch::Unknown) {
        err = L"Cannot determine the architecture of process " + std::to_wstring(pid) + L" (protected or terminating).";
        Close();
        return false;
    }
    if (arch_ != expected) {
        const wchar_t* build = kInjectorIs64 ? L"x64" : L"x86";
        err = std::wstring(L"Architecture mismatch: target is ") + ArchName(arch_) + L", this Ghost build is " +
              build + L". Use the " + ArchName(expected) + L" build to inject into this target.";
        Close();
        return false;
    }

    std::wstring fullPath;
    if (GetProcessImagePath(pid, fullPath)) {
        imageName_ = BaseName(fullPath);
    } else {
        imageName_ = L"PID " + std::to_wstring(pid);
    }
    err.clear();
    return true;
}

bool TargetProcess::Read(uintptr_t remote, void* local, size_t size) const {
    if (size == 0) {
        return true;
    }
    SIZE_T got = 0;
    return ReadProcessMemory(handle_, reinterpret_cast<LPCVOID>(remote), local, size, &got) != FALSE && got == size;
}

bool TargetProcess::Write(uintptr_t remote, const void* local, size_t size) const {
    if (size == 0) {
        return true;
    }
    SIZE_T written = 0;
    return WriteProcessMemory(handle_, reinterpret_cast<LPVOID>(remote), local, size, &written) != FALSE && written == size;
}

uintptr_t TargetProcess::Alloc(size_t size, DWORD protection) const {
    return reinterpret_cast<uintptr_t>(VirtualAllocEx(handle_, nullptr, size, MEM_COMMIT | MEM_RESERVE, protection));
}

bool TargetProcess::Free(uintptr_t remote) const {
    return VirtualFreeEx(handle_, reinterpret_cast<LPVOID>(remote), 0, MEM_RELEASE) != FALSE;
}

bool TargetProcess::Protect(uintptr_t remote, size_t size, DWORD protection, DWORD* oldProtect) const {
    DWORD old = 0;
    if (!VirtualProtectEx(handle_, reinterpret_cast<LPVOID>(remote), size, protection, &old)) {
        return false;
    }
    if (oldProtect != nullptr) {
        *oldProtect = old;
    }
    return true;
}

bool TargetProcess::SnapshotModules(std::vector<ModuleEntry>& out) const {
    return EnumerateModules(pid_, out);
}

bool TargetProcess::FindModule(const std::wstring& name, ModuleEntry& out) const {
    const std::wstring wanted = NormalizeModuleName(name);
    std::vector<ModuleEntry> modules;
    if (!SnapshotModules(modules)) {
        return false;
    }
    for (const ModuleEntry& module : modules) {
        if (ToLower(module.name) == wanted) {
            out = module;
            return true;
        }
    }
    return false;
}

bool TargetProcess::EnsureModuleLoaded(const std::wstring& name, ModuleEntry& out, const LogFn& log,
                                       std::wstring& err) const {
    if (FindModule(name, out)) {
        return true;
    }
    const std::wstring loadName = NormalizeModuleName(name);
    if (log) {
        log(L"Module " + loadName + L" is not loaded in the target; loading it there.");
    }
    uintptr_t moduleResult = 0;
    if (!LoadLibraryRemote(loadName, &moduleResult, err)) {
        return false;
    }
    if (!FindModule(loadName, out)) {
        err = L"Loaded " + loadName + L" in the target but it did not appear in the target module list.";
        return false;
    }
    return true;
}

bool TargetProcess::LoadLibraryRemote(const std::wstring& path, uintptr_t* moduleOut, std::wstring& err) const {
    if (moduleOut != nullptr) {
        *moduleOut = 0;
    }
    const size_t bytes = (path.size() + 1) * sizeof(wchar_t);
    const uintptr_t remote = Alloc(bytes, PAGE_READWRITE);
    if (remote == 0) {
        err = L"VirtualAllocEx for the path buffer failed: " + FormatWin32Error(GetLastError());
        return false;
    }
    if (!Write(remote, path.c_str(), bytes)) {
        const DWORD error = GetLastError();
        Free(remote);
        err = L"WriteProcessMemory for the path buffer failed: " + FormatWin32Error(error);
        return false;
    }

    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    auto loadLibraryW = ProcAddressAs<LPTHREAD_START_ROUTINE>(kernel32, "LoadLibraryW");
    if (loadLibraryW == nullptr) {
        Free(remote);
        err = L"Cannot resolve LoadLibraryW in kernel32.dll.";
        return false;
    }

    DWORD threadId = 0;
    HANDLE rawThread = CreateRemoteThread(handle_, nullptr, 0, loadLibraryW, reinterpret_cast<LPVOID>(remote), 0,
                                          &threadId);
    if (rawThread == nullptr) {
        const DWORD error = GetLastError();
        Free(remote);
        err = L"CreateRemoteThread(LoadLibraryW) failed: " + FormatWin32Error(error);
        return false;
    }
    UniqueHandle thread(rawThread);

    const DWORD wait = WaitForSingleObject(thread.get(), kWaitTimeoutMs);
    if (wait != WAIT_OBJECT_0) {
        err = wait == WAIT_TIMEOUT
                  ? L"Timed out after 15 s waiting for remote LoadLibraryW(" + path + L")."
                  : L"Waiting for remote LoadLibraryW failed: " + FormatWin32Error(GetLastError());
        return false;
    }

    DWORD exitCode = 0;
    if (!GetExitCodeThread(thread.get(), &exitCode)) {
        const DWORD error = GetLastError();
        Free(remote);
        err = L"GetExitCodeThread failed: " + FormatWin32Error(error);
        return false;
    }
    if (exitCode == 0) {
        Free(remote);
        err = L"Remote LoadLibraryW(" + path + L") returned 0 (the module failed to load in the target).";
        return false;
    }
    if (moduleOut != nullptr) {
        *moduleOut = exitCode;
    }
    Free(remote);
    return true;
}

bool TargetProcess::ReadCString(uintptr_t remote, size_t maxLen, std::string& out) const {
    out.clear();
    char buffer[32];
    size_t offset = 0;
    while (offset < maxLen) {
        const size_t chunk = (maxLen - offset) < sizeof(buffer) ? (maxLen - offset) : sizeof(buffer);
        SIZE_T got = 0;
        if (!ReadProcessMemory(handle_, reinterpret_cast<LPCVOID>(remote + offset), buffer, chunk, &got) ||
            got != chunk) {
            return false;
        }
        for (size_t i = 0; i < chunk; ++i) {
            if (buffer[i] == '\0') {
                return true;
            }
            out.push_back(buffer[i]);
        }
        offset += chunk;
    }
    return false;
}

bool TargetProcess::ResolveExportAt(uintptr_t moduleBase, const std::string* name, WORD ordinal, bool byOrdinal,
                                    uintptr_t& out, int depth, const LogFn& log, std::wstring& err) const {
    if (depth > 8) {
        err = L"Export forwarder chain is too deep.";
        return false;
    }

    IMAGE_DOS_HEADER dos{};
    if (!Read(moduleBase, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) {
        err = L"Cannot read the DOS header of the target module at " + HexValue(moduleBase) + L".";
        return false;
    }
    if (dos.e_lfanew <= 0 || dos.e_lfanew > 0x100000) {
        err = L"Invalid e_lfanew in the target module at " + HexValue(moduleBase) + L".";
        return false;
    }

    IMAGE_NT_HEADERS nt{};
    if (!Read(moduleBase + static_cast<uintptr_t>(dos.e_lfanew), &nt, sizeof(nt)) ||
        nt.Signature != IMAGE_NT_SIGNATURE) {
        err = L"Cannot read the NT headers of the target module at " + HexValue(moduleBase) + L".";
        return false;
    }
    constexpr WORD kExpectedMagic = kInjectorIs64 ? IMAGE_NT_OPTIONAL_HDR64_MAGIC : IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    if (nt.OptionalHeader.Magic != kExpectedMagic) {
        err = L"Target module at " + HexValue(moduleBase) + L" has an unexpected bitness in its headers.";
        return false;
    }

    const IMAGE_DATA_DIRECTORY& directory = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (directory.VirtualAddress == 0 || directory.Size < sizeof(IMAGE_EXPORT_DIRECTORY)) {
        err = L"Module " + HexValue(moduleBase) + L" has no export directory.";
        return false;
    }

    IMAGE_EXPORT_DIRECTORY exports{};
    if (!Read(moduleBase + directory.VirtualAddress, &exports, sizeof(exports))) {
        err = L"Cannot read the export directory of module " + HexValue(moduleBase) + L".";
        return false;
    }
    if (exports.NumberOfFunctions == 0 || exports.NumberOfFunctions > kMaxExportCount ||
        exports.NumberOfNames > kMaxExportCount) {
        err = L"Export directory of module " + HexValue(moduleBase) + L" has invalid counts.";
        return false;
    }

    std::vector<DWORD> functions(exports.NumberOfFunctions);
    if (!Read(moduleBase + exports.AddressOfFunctions, functions.data(), functions.size() * sizeof(DWORD))) {
        err = L"Cannot read the export address table of module " + HexValue(moduleBase) + L".";
        return false;
    }

    DWORD functionRva = 0;
    if (byOrdinal) {
        if (ordinal < exports.Base) {
            err = L"Export ordinal " + std::to_wstring(ordinal) + L" is below the export base.";
            return false;
        }
        const DWORD index = static_cast<DWORD>(ordinal - exports.Base);
        if (index >= exports.NumberOfFunctions) {
            err = L"Export ordinal " + std::to_wstring(ordinal) + L" is out of range.";
            return false;
        }
        functionRva = functions[index];
    } else {
        if (name == nullptr || exports.NumberOfNames == 0) {
            err = L"Module " + HexValue(moduleBase) + L" has no named exports.";
            return false;
        }
        std::vector<DWORD> names(exports.NumberOfNames);
        std::vector<WORD> ordinals(exports.NumberOfNames);
        if (!Read(moduleBase + exports.AddressOfNames, names.data(), names.size() * sizeof(DWORD)) ||
            !Read(moduleBase + exports.AddressOfNameOrdinals, ordinals.data(), ordinals.size() * sizeof(WORD))) {
            err = L"Cannot read the export name table of module " + HexValue(moduleBase) + L".";
            return false;
        }

        size_t low = 0;
        size_t high = names.size();
        bool found = false;
        std::string probe;
        while (low < high) {
            const size_t mid = low + (high - low) / 2;
            if (!ReadCString(moduleBase + names[mid], 512, probe)) {
                err = L"Cannot read an export name from module " + HexValue(moduleBase) + L".";
                return false;
            }
            const int cmp = std::strcmp(probe.c_str(), name->c_str());
            if (cmp == 0) {
                const WORD index = ordinals[mid];
                if (index >= functions.size()) {
                    err = L"Export ordinal index out of range in module " + HexValue(moduleBase) + L".";
                    return false;
                }
                functionRva = functions[index];
                found = true;
                break;
            }
            if (cmp < 0) {
                low = mid + 1;
            } else {
                high = mid;
            }
        }
        if (!found) {
            err = L"Export '" + WidenAscii(*name) + L"' was not found in module " + HexValue(moduleBase) + L".";
            return false;
        }
    }

    if (functionRva == 0) {
        err = L"Export resolves to a null address in module " + HexValue(moduleBase) + L".";
        return false;
    }

    if (functionRva >= directory.VirtualAddress && functionRva < directory.VirtualAddress + directory.Size) {
        std::string forwarder;
        if (!ReadCString(moduleBase + functionRva, 512, forwarder)) {
            err = L"Cannot read a forwarded export name from module " + HexValue(moduleBase) + L".";
            return false;
        }
        const size_t dot = forwarder.find('.');
        if (dot == std::string::npos || dot == 0 || dot + 1 >= forwarder.size()) {
            err = L"Malformed forwarded export '" + WidenAscii(forwarder) + L"'.";
            return false;
        }
        const std::string modulePart = forwarder.substr(0, dot);
        const std::string functionPart = forwarder.substr(dot + 1);

        ModuleEntry forwardedModule{};
        if (!EnsureModuleLoaded(WidenAscii(modulePart), forwardedModule, log, err)) {
            err = L"Resolving forwarded export '" + WidenAscii(forwarder) + L"': " + err;
            return false;
        }
        if (!functionPart.empty() && functionPart[0] == '#') {
            const unsigned long parsed = std::strtoul(functionPart.c_str() + 1, nullptr, 10);
            if (parsed == 0 || parsed > 0xFFFF) {
                err = L"Malformed forwarded ordinal '" + WidenAscii(forwarder) + L"'.";
                return false;
            }
            return ResolveExportAt(forwardedModule.base, nullptr, static_cast<WORD>(parsed), true, out, depth + 1, log,
                                   err);
        }
        return ResolveExportAt(forwardedModule.base, &functionPart, 0, false, out, depth + 1, log, err);
    }

    out = moduleBase + functionRva;
    return true;
}

bool TargetProcess::ResolveExport(const ModuleEntry& module, const std::string& funcName, uintptr_t& out,
                                  const LogFn& log, std::wstring& err) const {
    return ResolveExportAt(module.base, &funcName, 0, false, out, 0, log, err);
}

bool TargetProcess::ResolveExportByOrdinal(const ModuleEntry& module, WORD ordinal, uintptr_t& out,
                                           const LogFn& log, std::wstring& err) const {
    return ResolveExportAt(module.base, nullptr, ordinal, true, out, 0, log, err);
}

bool TargetProcess::ResolveImport(const std::wstring& moduleName, const std::string& funcName, uintptr_t& out,
                                  const LogFn& log, std::wstring& err) const {
    ModuleEntry module{};
    if (!EnsureModuleLoaded(moduleName, module, log, err)) {
        return false;
    }
    return ResolveExportAt(module.base, &funcName, 0, false, out, 0, log, err);
}

bool TargetProcess::ResolveImportByOrdinal(const std::wstring& moduleName, WORD ordinal, uintptr_t& out,
                                           const LogFn& log, std::wstring& err) const {
    ModuleEntry module{};
    if (!EnsureModuleLoaded(moduleName, module, log, err)) {
        return false;
    }
    return ResolveExportAt(module.base, nullptr, ordinal, true, out, 0, log, err);
}
