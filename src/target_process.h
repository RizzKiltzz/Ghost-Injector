#pragma once

#include "common.h"
#include "pe.h"
#include "processes.h"

class TargetProcess {
public:
    TargetProcess() = default;
    ~TargetProcess();
    TargetProcess(const TargetProcess&) = delete;
    TargetProcess& operator=(const TargetProcess&) = delete;

    bool Open(DWORD pid, std::wstring& err);
    void Close();

    bool valid() const { return handle_ != nullptr; }
    HANDLE handle() const { return handle_; }
    DWORD pid() const { return pid_; }
    Arch arch() const { return arch_; }
    const std::wstring& imageName() const { return imageName_; }

    bool Read(uintptr_t remote, void* local, size_t size) const;
    bool Write(uintptr_t remote, const void* local, size_t size) const;
    uintptr_t Alloc(size_t size, DWORD protection = PAGE_EXECUTE_READWRITE) const;
    bool Free(uintptr_t remote) const;
    bool Protect(uintptr_t remote, size_t size, DWORD protection, DWORD* oldProtect = nullptr) const;

    bool SnapshotModules(std::vector<ModuleEntry>& out) const;
    bool FindModule(const std::wstring& name, ModuleEntry& out) const;
    bool EnsureModuleLoaded(const std::wstring& name, ModuleEntry& out, const LogFn& log, std::wstring& err) const;

    bool LoadLibraryRemote(const std::wstring& path, uintptr_t* moduleOut, std::wstring& err) const;

    bool ResolveExport(const ModuleEntry& module, const std::string& funcName, uintptr_t& out,
                       const LogFn& log, std::wstring& err) const;
    bool ResolveExportByOrdinal(const ModuleEntry& module, WORD ordinal, uintptr_t& out,
                                const LogFn& log, std::wstring& err) const;
    bool ResolveImport(const std::wstring& moduleName, const std::string& funcName, uintptr_t& out,
                       const LogFn& log, std::wstring& err) const;
    bool ResolveImportByOrdinal(const std::wstring& moduleName, WORD ordinal, uintptr_t& out,
                                const LogFn& log, std::wstring& err) const;

    bool ReadCString(uintptr_t remote, size_t maxLen, std::string& out) const;

private:
    bool ResolveExportAt(uintptr_t moduleBase, const std::string* name, WORD ordinal, bool byOrdinal,
                         uintptr_t& out, int depth, const LogFn& log, std::wstring& err) const;

    HANDLE handle_ = nullptr;
    DWORD pid_ = 0;
    Arch arch_ = Arch::Unknown;
    std::wstring imageName_;
};
