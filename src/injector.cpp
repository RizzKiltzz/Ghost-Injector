#include "injector.h"

#include "helper.h"
#include "manualmap.h"
#include "pe.h"
#include "target_process.h"

#include <algorithm>
#include <cwctype>

namespace {

constexpr DWORD kLoadTimeoutMs = 15000;
constexpr DWORD kThreadHijackTimeoutMs = 10000;
constexpr DWORD kApcPollTimeoutMs = 5000;
constexpr DWORD kPollIntervalMs = 25;

using PfnNtCreateThreadEx = LONG(NTAPI*)(PHANDLE, ACCESS_MASK, PVOID, HANDLE, PVOID, PVOID, ULONG, SIZE_T, SIZE_T,
                                         SIZE_T, PVOID);

InjectResult Ok(std::wstring message) {
    InjectResult result;
    result.ok = true;
    result.message = std::move(message);
    return result;
}

InjectResult Fail(std::wstring message) {
    InjectResult result;
    result.ok = false;
    result.message = std::move(message);
    return result;
}

std::wstring NtStatusText(LONG status) {
    return Format(L"NTSTATUS 0x%08X", static_cast<unsigned long>(status));
}

LPTHREAD_START_ROUTINE LoadLibraryWAddress() {
    return ProcAddressAs<LPTHREAD_START_ROUTINE>(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
}

bool WaitForRemoteThread(HANDLE thread, DWORD timeoutMs, DWORD& exitCode, bool& timedOut) {
    timedOut = false;
    const DWORD wait = WaitForSingleObject(thread, timeoutMs);
    if (wait == WAIT_TIMEOUT) {
        timedOut = true;
        return false;
    }
    if (wait != WAIT_OBJECT_0) {
        return false;
    }
    return GetExitCodeThread(thread, &exitCode) != FALSE;
}

bool DllNameLoaded(const TargetProcess& target, const std::wstring& dllName) {
    std::vector<ModuleEntry> modules;
    if (!target.SnapshotModules(modules)) {
        return false;
    }
    const std::wstring wanted = ToLower(dllName);
    for (const ModuleEntry& module : modules) {
        if (ToLower(module.name) == wanted) {
            return true;
        }
    }
    return false;
}

InjectResult InjectViaCreateRemoteThread(const TargetProcess& target, const std::wstring& path, const LogFn& log) {
    LPTHREAD_START_ROUTINE loadLibraryW = LoadLibraryWAddress();
    if (loadLibraryW == nullptr) {
        return Fail(L"Cannot resolve LoadLibraryW in kernel32.dll.");
    }

    const size_t bytes = (path.size() + 1) * sizeof(wchar_t);
    const uintptr_t remote = target.Alloc(bytes, PAGE_READWRITE);
    if (remote == 0) {
        return Fail(L"VirtualAllocEx failed: " + FormatWin32Error(GetLastError()));
    }
    if (!target.Write(remote, path.c_str(), bytes)) {
        const DWORD error = GetLastError();
        target.Free(remote);
        return Fail(L"WriteProcessMemory failed: " + FormatWin32Error(error));
    }

    log(L"Path buffer at " + HexValue(remote) + L", LoadLibraryW at " + HexValue(reinterpret_cast<uintptr_t>(loadLibraryW)) +
        L".");
    DWORD threadId = 0;
    UniqueHandle thread(CreateRemoteThread(target.handle(), nullptr, 0, loadLibraryW,
                                           reinterpret_cast<LPVOID>(remote), 0, &threadId));
    if (!thread) {
        const DWORD error = GetLastError();
        target.Free(remote);
        return Fail(L"CreateRemoteThread failed: " + FormatWin32Error(error));
    }

    log(L"Remote thread " + std::to_wstring(threadId) + L" created; waiting for LoadLibraryW to return.");
    DWORD exitCode = 0;
    bool timedOut = false;
    if (!WaitForRemoteThread(thread.get(), kLoadTimeoutMs, exitCode, timedOut)) {
        if (timedOut) {
            return Fail(L"Timed out after 15 s waiting for LoadLibraryW; the remote thread is still running and its "
                        L"path buffer was left allocated.");
        }
        const DWORD error = GetLastError();
        target.Free(remote);
        return Fail(L"Waiting for the remote thread failed: " + FormatWin32Error(error));
    }

    target.Free(remote);
    if (exitCode == 0) {
        return Fail(L"LoadLibraryW returned 0 in the target (the DLL failed to load there).");
    }
    return Ok(L"Loaded " + BaseName(path) + L" via CreateRemoteThread (remote thread " + std::to_wstring(threadId) +
              L", module handle " + HexValue(exitCode) + L").");
}

InjectResult InjectViaNtCreateThreadEx(const TargetProcess& target, const std::wstring& path, const LogFn& log,
                                       bool hideThread) {
    auto ntCreateThreadEx = ProcAddressAs<PfnNtCreateThreadEx>(GetModuleHandleW(L"ntdll.dll"), "NtCreateThreadEx");
    if (ntCreateThreadEx == nullptr) {
        return Fail(L"NtCreateThreadEx is not exported by ntdll.dll on this system.");
    }
    LPTHREAD_START_ROUTINE loadLibraryW = LoadLibraryWAddress();
    if (loadLibraryW == nullptr) {
        return Fail(L"Cannot resolve LoadLibraryW in kernel32.dll.");
    }

    const size_t bytes = (path.size() + 1) * sizeof(wchar_t);
    const uintptr_t remote = target.Alloc(bytes, PAGE_READWRITE);
    if (remote == 0) {
        return Fail(L"VirtualAllocEx failed: " + FormatWin32Error(GetLastError()));
    }
    if (!target.Write(remote, path.c_str(), bytes)) {
        const DWORD error = GetLastError();
        target.Free(remote);
        return Fail(L"WriteProcessMemory failed: " + FormatWin32Error(error));
    }

    log(L"Path buffer at " + HexValue(remote) + L", LoadLibraryW at " + HexValue(reinterpret_cast<uintptr_t>(loadLibraryW)) +
        L".");
    HANDLE rawThread = nullptr;
    const ULONG createFlags = hideThread ? 0x4u : 0u;
    const LONG status = ntCreateThreadEx(&rawThread, THREAD_ALL_ACCESS, nullptr, target.handle(),
                                         reinterpret_cast<PVOID>(loadLibraryW), reinterpret_cast<PVOID>(remote),
                                         createFlags, 0, 0, 0, nullptr);
    if (status < 0 || rawThread == nullptr) {
        target.Free(remote);
        return Fail(L"NtCreateThreadEx failed: " + NtStatusText(status));
    }
    UniqueHandle thread(rawThread);

    log(L"Native thread created via NtCreateThreadEx; waiting for LoadLibraryW to return.");
    DWORD exitCode = 0;
    bool timedOut = false;
    if (!WaitForRemoteThread(thread.get(), kLoadTimeoutMs, exitCode, timedOut)) {
        if (timedOut) {
            return Fail(L"Timed out after 15 s waiting for LoadLibraryW; the remote thread is still running and its "
                        L"path buffer was left allocated.");
        }
        const DWORD error = GetLastError();
        target.Free(remote);
        return Fail(L"Waiting for the native thread failed: " + FormatWin32Error(error));
    }

    target.Free(remote);
    if (exitCode == 0) {
        return Fail(L"LoadLibraryW returned 0 in the target (the DLL failed to load there).");
    }
    return Ok(L"Loaded " + BaseName(path) + L" via NtCreateThreadEx (module handle " + HexValue(exitCode) + L").");
}

InjectResult InjectViaQueueUserAPC(const TargetProcess& target, const std::wstring& path, const LogFn& log) {
    LPTHREAD_START_ROUTINE loadLibraryW = LoadLibraryWAddress();
    if (loadLibraryW == nullptr) {
        return Fail(L"Cannot resolve LoadLibraryW in kernel32.dll.");
    }

    const size_t bytes = (path.size() + 1) * sizeof(wchar_t);
    const uintptr_t remote = target.Alloc(bytes, PAGE_READWRITE);
    if (remote == 0) {
        return Fail(L"VirtualAllocEx failed: " + FormatWin32Error(GetLastError()));
    }
    if (!target.Write(remote, path.c_str(), bytes)) {
        const DWORD error = GetLastError();
        target.Free(remote);
        return Fail(L"WriteProcessMemory failed: " + FormatWin32Error(error));
    }

    std::vector<ThreadEntry> threads;
    if (!EnumerateThreads(target.pid(), threads) || threads.empty()) {
        target.Free(remote);
        return Fail(L"No threads found in the target process.");
    }

    size_t queued = 0;
    size_t firstError = 0;
    for (const ThreadEntry& entry : threads) {
        UniqueHandle thread(OpenThread(THREAD_SET_CONTEXT, FALSE, entry.tid));
        if (!thread) {
            if (firstError == 0) {
                firstError = GetLastError();
            }
            continue;
        }
        if (QueueUserAPC(reinterpret_cast<PAPCFUNC>(loadLibraryW), thread.get(),
                         static_cast<ULONG_PTR>(remote)) != 0) {
            ++queued;
        } else if (firstError == 0) {
            firstError = GetLastError();
        }
    }

    if (queued == 0) {
        target.Free(remote);
        return Fail(L"QueueUserAPC failed for every target thread: " + FormatWin32Error(static_cast<DWORD>(firstError)));
    }

    log(L"Queued LoadLibraryW to " + std::to_wstring(queued) + L" of " + std::to_wstring(threads.size()) +
        L" target thread(s); waiting up to 5 s for an alertable wait.");
    const std::wstring dllName = ToLower(BaseName(path));
    const ULONGLONG start = GetTickCount64();
    while (GetTickCount64() - start < kApcPollTimeoutMs) {
        std::vector<ModuleEntry> modules;
        if (target.SnapshotModules(modules)) {
            for (const ModuleEntry& module : modules) {
                if (ToLower(module.name) == dllName) {
                    return Ok(L"Loaded " + BaseName(path) + L" via QueueUserAPC (module at " + HexValue(module.base) +
                              L"). Queued APC stubs and the path buffer stay allocated until process exit.");
                }
            }
        }
        Sleep(kPollIntervalMs);
    }

    return Fail(L"Queued APCs were not delivered within 5 s: every target thread must enter an alertable wait. The "
                L"requests remain queued, so " + BaseName(path) +
                L" can still load later; the remote path buffer was intentionally left allocated.");
}

size_t AlignUp(size_t value, size_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

InjectResult InjectViaThreadHijack(const TargetProcess& target, const std::wstring& path, const LogFn& log) {
    LPTHREAD_START_ROUTINE loadLibraryW = LoadLibraryWAddress();
    if (loadLibraryW == nullptr) {
        return Fail(L"Cannot resolve LoadLibraryW in kernel32.dll.");
    }

    std::vector<ThreadEntry> threads;
    if (!EnumerateThreads(target.pid(), threads) || threads.empty()) {
        return Fail(L"No threads found in the target process.");
    }
    DWORD targetTid = threads.front().tid;
    for (const ThreadEntry& entry : threads) {
        if (entry.tid == target.pid()) {
            targetTid = entry.tid;
            break;
        }
    }

    UniqueHandle thread(OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT |
                                       THREAD_QUERY_INFORMATION,
                                   FALSE, targetTid));
    if (!thread) {
        return Fail(L"OpenThread(" + std::to_wstring(targetTid) + L") failed: " + FormatWin32Error(GetLastError()));
    }
    if (SuspendThread(thread.get()) == static_cast<DWORD>(-1)) {
        return Fail(L"SuspendThread(" + std::to_wstring(targetTid) + L") failed: " + FormatWin32Error(GetLastError()));
    }

    auto resumeAndFail = [&](std::wstring message) {
        ResumeThread(thread.get());
        return Fail(std::move(message));
    };

    alignas(16) CONTEXT saved{};
    saved.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(thread.get(), &saved)) {
        const DWORD error = GetLastError();
        return resumeAndFail(L"GetThreadContext failed: " + FormatWin32Error(error));
    }

    const size_t pathBytes = (path.size() + 1) * sizeof(wchar_t);
    const size_t stubOffset = AlignUp(pathBytes, 16);
    const size_t resultOffset = stubOffset + 64;
    const size_t stackOffset = AlignUp(resultOffset + 16, 16);
    const size_t stackSize = 0x8000;
    const size_t totalSize = stackOffset + stackSize;

    const uintptr_t block = target.Alloc(totalSize, PAGE_EXECUTE_READWRITE);
    if (block == 0) {
        return resumeAndFail(L"VirtualAllocEx failed: " + FormatWin32Error(GetLastError()));
    }
    const uintptr_t pathAddress = block;
    const uintptr_t stubAddress = block + stubOffset;
    const uintptr_t resultAddress = block + resultOffset;
    const uintptr_t stackTop = (block + totalSize) & ~static_cast<uintptr_t>(15);

    std::vector<uint8_t> stub;
    stub.reserve(64);
    const auto emit8 = [&](uint8_t value) { stub.push_back(value); };
    const auto emit32 = [&](uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            stub.push_back(static_cast<uint8_t>(value >> (8 * i)));
        }
    };
    const auto emit64 = [&](uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            stub.push_back(static_cast<uint8_t>(value >> (8 * i)));
        }
    };

    const uintptr_t resultSize = sizeof(uintptr_t);
    const uintptr_t resultSentinel = ~static_cast<uintptr_t>(0);
    if constexpr (kInjectorIs64) {
        emit8(0x48); emit8(0xB9); emit64(pathAddress);
        emit8(0x48); emit8(0xB8); emit64(reinterpret_cast<uint64_t>(loadLibraryW));
        emit8(0x48); emit8(0x83); emit8(0xEC); emit8(0x20);
        emit8(0xFF); emit8(0xD0);
        emit8(0x48); emit8(0x83); emit8(0xC4); emit8(0x20);
        emit8(0x48); emit8(0xB9); emit64(resultAddress);
        emit8(0x48); emit8(0x89); emit8(0x01);
        emit8(0xEB); emit8(0xFE);
    } else {
        emit8(0x68); emit32(static_cast<uint32_t>(pathAddress));
        emit8(0xB8); emit32(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(loadLibraryW)));
        emit8(0xFF); emit8(0xD0);
        emit8(0x83); emit8(0xC4); emit8(0x04);
        emit8(0xB9); emit32(static_cast<uint32_t>(resultAddress));
        emit8(0x89); emit8(0x01);
        emit8(0xEB); emit8(0xFE);
    }

    const uintptr_t sentinel = resultSentinel;
    bool written = target.Write(pathAddress, path.c_str(), pathBytes) &&
                   target.Write(stubAddress, stub.data(), stub.size()) &&
                   target.Write(resultAddress, &sentinel, resultSize);
    if (!written) {
        const DWORD error = GetLastError();
        target.Free(block);
        return resumeAndFail(L"WriteProcessMemory failed: " + FormatWin32Error(error));
    }

    CONTEXT hijacked = saved;
    uintptr_t originalPc = 0;
#ifdef _WIN64
    originalPc = static_cast<uintptr_t>(saved.Rip);
    hijacked.Rip = stubAddress;
    hijacked.Rsp = stackTop;
#else
    originalPc = saved.Eip;
    hijacked.Eip = static_cast<DWORD>(stubAddress);
    hijacked.Esp = static_cast<DWORD>(stackTop);
#endif

    log(L"Hijacking thread " + std::to_wstring(targetTid) + L" (original PC " + HexValue(originalPc) + L", stub " +
        HexValue(stubAddress) + L", new stack top " + HexValue(stackTop) + L").");
    if (!SetThreadContext(thread.get(), &hijacked)) {
        const DWORD error = GetLastError();
        target.Free(block);
        return resumeAndFail(L"SetThreadContext (hijack) failed: " + FormatWin32Error(error));
    }
    if (ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
        const DWORD error = GetLastError();
        const bool restored = SetThreadContext(thread.get(), &saved) != FALSE;
        if (restored) {
            ResumeThread(thread.get());
            target.Free(block);
        }
        return Fail(L"ResumeThread (hijack) failed: " + FormatWin32Error(error) +
                    (restored ? L"" : L" (the original context could not be restored; the remote block was left "
                                      L"allocated)"));
    }

    uintptr_t result = resultSentinel;
    const ULONGLONG start = GetTickCount64();
    bool threadExited = false;
    while (GetTickCount64() - start < kThreadHijackTimeoutMs) {
        if (!target.Read(resultAddress, &result, resultSize)) {
            result = resultSentinel;
        }
        if (result != resultSentinel) {
            break;
        }
        if (WaitForSingleObject(thread.get(), 0) == WAIT_OBJECT_0) {
            threadExited = true;
            break;
        }
        Sleep(kPollIntervalMs);
    }

    const DWORD suspendResult = SuspendThread(thread.get());
    bool restored = false;
    if (suspendResult != static_cast<DWORD>(-1)) {
        restored = SetThreadContext(thread.get(), &saved) != FALSE;
        ResumeThread(thread.get());
    }
    if (restored) {
        target.Free(block);
    }

    if (!restored) {
        return Fail(L"Thread hijack: the original context of thread " + std::to_wstring(targetTid) +
                    L" could not be restored; its remote block at " + HexValue(block) + L" was left allocated.");
    }
    if (threadExited) {
        return Fail(L"Thread hijack: the hijacked thread exited before LoadLibraryW returned; original context restored.");
    }
    if (result == resultSentinel) {
        return Fail(L"Thread hijack timed out after 10 s; the original thread context was restored.");
    }
    if (result == 0) {
        return Fail(L"Thread hijack: LoadLibraryW returned 0 in the target (the DLL failed to load there).");
    }
    return Ok(L"Loaded " + BaseName(path) + L" via thread hijack (thread " + std::to_wstring(targetTid) +
              L", original context restored).");
}

}

const wchar_t* MethodName(Method method) {
    switch (method) {
        case Method::CreateRemoteThread: return L"CreateRemoteThread";
        case Method::NtCreateThreadEx: return L"NtCreateThreadEx";
        case Method::QueueUserAPC: return L"QueueUserAPC";
        case Method::ThreadHijack: return L"Thread Hijack";
        case Method::ManualMap: return L"Manual Map";
    }
    return L"CreateRemoteThread";
}

bool ParseMethod(const std::wstring& text, Method& out) {
    std::wstring key;
    for (const wchar_t c : text) {
        if (iswalnum(c)) {
            key.push_back(static_cast<wchar_t>(towlower(c)));
        }
    }
    if (key == L"crt" || key == L"createremotethread" || key == L"loadlibrary") {
        out = Method::CreateRemoteThread;
        return true;
    }
    if (key == L"nt" || key == L"ntcreatethreadex") {
        out = Method::NtCreateThreadEx;
        return true;
    }
    if (key == L"apc" || key == L"queueuserapc") {
        out = Method::QueueUserAPC;
        return true;
    }
    if (key == L"hijack" || key == L"threadhijack") {
        out = Method::ThreadHijack;
        return true;
    }
    if (key == L"manual" || key == L"manualmap" || key == L"mm") {
        out = Method::ManualMap;
        return true;
    }
    return false;
}

namespace {

using PfnNtQueryInformationProcess = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);

struct ProcessBasicInformation {
    LONG ExitStatus;
    PVOID PebBaseAddress;
    ULONG_PTR AffinityMask;
    LONG BasePriority;
    HANDLE UniqueProcessId;
    HANDLE InheritedFromUniqueProcessId;
};

bool UnlinkModuleFromPeb(const TargetProcess& target, uintptr_t moduleBase, std::wstring& err) {
    auto ntQuery = ProcAddressAs<PfnNtQueryInformationProcess>(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess");
    if (ntQuery == nullptr) {
        err = L"NtQueryInformationProcess is not available.";
        return false;
    }
    ProcessBasicInformation basic{};
    ULONG returned = 0;
    const LONG status = ntQuery(target.handle(), 0, &basic, sizeof(basic), &returned);
    if (status < 0 || basic.PebBaseAddress == nullptr) {
        err = L"Cannot read the target PEB: " + Format(L"NTSTATUS 0x%08X", static_cast<unsigned long>(status));
        return false;
    }

    const bool x64 = target.arch() == Arch::X64;
    const uintptr_t peb = reinterpret_cast<uintptr_t>(basic.PebBaseAddress);
    const auto readPtr = [&](uintptr_t address, uintptr_t& value) {
        return target.Read(address, &value, sizeof(value));
    };
    const auto writePtr = [&](uintptr_t address, uintptr_t value) {
        return target.Write(address, &value, sizeof(value));
    };

    uintptr_t ldr = 0;
    if (!readPtr(peb + (x64 ? 0x18u : 0x0Cu), ldr) || ldr == 0) {
        err = L"Cannot read PEB.Ldr.";
        return false;
    }
    const uintptr_t listOffsets[3] = {x64 ? 0x10u : 0x0Cu, x64 ? 0x20u : 0x14u, x64 ? 0x30u : 0x1Cu};
    const uintptr_t linkOffsets[3] = {0x00u, x64 ? 0x10u : 0x08u, x64 ? 0x20u : 0x10u};
    const uintptr_t dllBaseOffset = x64 ? 0x30u : 0x18u;
    const uintptr_t head = ldr + listOffsets[0];

    uintptr_t entry = 0;
    if (!readPtr(head, entry)) {
        err = L"Cannot read the loader module list.";
        return false;
    }
    uintptr_t found = 0;
    for (int i = 0; i < 1024 && entry != 0 && entry != head; ++i) {
        uintptr_t base = 0;
        if (!readPtr(entry + dllBaseOffset, base)) {
            err = L"Cannot read a loader module entry.";
            return false;
        }
        if (base == moduleBase) {
            found = entry;
            break;
        }
        if (!readPtr(entry, entry)) {
            err = L"Cannot walk the loader module list.";
            return false;
        }
    }
    if (found == 0) {
        err = L"The module was not found in the loader lists.";
        return false;
    }

    for (int list = 0; list < 3; ++list) {
        const uintptr_t node = found + linkOffsets[list];
        uintptr_t flink = 0;
        uintptr_t blink = 0;
        if (!readPtr(node, flink) || !readPtr(node + sizeof(uintptr_t), blink) || flink == 0 || blink == 0) {
            err = L"Cannot read a loader list link.";
            return false;
        }
        if (!writePtr(blink + linkOffsets[list], flink) || !writePtr(flink + linkOffsets[list], blink)) {
            err = L"Cannot unlink the module from the loader lists.";
            return false;
        }
    }
    err.clear();
    return true;
}

}

InjectResult InjectDll(DWORD pid, const std::wstring& dllPath, const InjectOptions& options, const LogFn& log) {
    const auto emit = [&](const std::wstring& line) {
        if (log) {
            log(line);
        }
    };
    const auto fail = [&](const std::wstring& message) {
        emit(L"[-] " + message);
        return Fail(message);
    };
    const auto succeed = [&](const std::wstring& message) {
        emit(L"[+] " + message);
        return Ok(message);
    };

    std::vector<wchar_t> fullPathBuffer(32768, L'\0');
    const DWORD fullPathLength = GetFullPathNameW(dllPath.c_str(), static_cast<DWORD>(fullPathBuffer.size()),
                                                  fullPathBuffer.data(), nullptr);
    const std::wstring path = (fullPathLength > 0 && fullPathLength < fullPathBuffer.size())
                                  ? std::wstring(fullPathBuffer.data(), fullPathLength)
                                  : dllPath;

    emit(L"DLL: " + path);
    emit(L"Method: " + std::wstring(MethodName(options.method)) +
         (options.method == Method::ManualMap && options.eraseHeaders ? L" (erase PE headers)" : L""));

    std::vector<uint8_t> file;
    std::wstring error;
    if (!ReadFileBytes(path, file, error)) {
        return fail(L"Cannot read DLL: " + error);
    }
    PeInfo pe{};
    if (!ParsePeHeaders(file, pe, error)) {
        return fail(L"Invalid DLL: " + error);
    }
    if (!pe.isDll) {
        return fail(L"File is a PE image but not a DLL: " + path);
    }
    const wchar_t* fileArch = pe.machine == IMAGE_FILE_MACHINE_AMD64
                                  ? L"x64"
                                  : (pe.machine == IMAGE_FILE_MACHINE_I386 ? L"x86" : L"an unsupported architecture");

    Arch targetArch = Arch::Unknown;
    {
        UniqueHandle query(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
        if (query) {
            targetArch = GetProcessArch(query.get());
        }
    }
    if (targetArch == Arch::Arm64) {
        return fail(L"Target process " + std::to_wstring(pid) + L" is arm64; only x64 and x86 targets are supported.");
    }
    if ((targetArch == Arch::X64 || targetArch == Arch::X86) && targetArch != kInjectorArch) {
        const WORD expectedMachine = targetArch == Arch::X64 ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_I386;
        if (pe.machine != expectedMachine) {
            return fail(std::wstring(L"DLL architecture mismatch: the DLL is ") + fileArch + L", target is " +
                        ArchName(targetArch) + L".");
        }
        if (!EmbeddedHelperAvailable()) {
            return fail(std::wstring(L"This Ghost build contains only the ") + (kInjectorIs64 ? L"x64" : L"x86") +
                        L" engine, so it cannot inject into a " + ArchName(targetArch) + L" target.");
        }
        std::wstring imagePath;
        const std::wstring imageName =
            GetProcessImagePath(pid, imagePath) ? BaseName(imagePath) : (L"PID " + std::to_wstring(pid));
        emit(L"Target: " + imageName + L" (PID " + std::to_wstring(pid) + L", " + ArchName(targetArch) + L")");
        if (options.eraseHeaders && options.method != Method::ManualMap) {
            emit(L"Note: 'erase PE headers' only applies to Manual Map; ignored for this method.");
        }
        const InjectResult helperResult = RunEmbeddedHelper(pid, path, targetArch, options, log);
        return helperResult.ok ? succeed(helperResult.message) : fail(helperResult.message);
    }

    if (pe.machine != kInjectorMachine) {
        const wchar_t* targetArchName = (targetArch == Arch::X64 || targetArch == Arch::X86)
                                            ? ArchName(targetArch)
                                            : (kInjectorIs64 ? L"x64" : L"x86");
        return fail(std::wstring(L"DLL architecture mismatch: the DLL is ") + fileArch + L", target is " +
                    targetArchName + L".");
    }

    TargetProcess target;
    if (!target.Open(pid, error)) {
        return fail(error);
    }
    emit(L"Target: " + target.imageName() + L" (PID " + std::to_wstring(pid) + L", " + ArchName(target.arch()) + L")");
    if (options.eraseHeaders && options.method != Method::ManualMap) {
        emit(L"Note: 'erase PE headers' only applies to Manual Map; ignored for this method.");
    }

    InjectResult result;
    switch (options.method) {
        case Method::CreateRemoteThread:
            result = options.hideThreadFromDebugger ? InjectViaNtCreateThreadEx(target, path, log, true)
                                                    : InjectViaCreateRemoteThread(target, path, log);
            break;
        case Method::NtCreateThreadEx:
            result = InjectViaNtCreateThreadEx(target, path, log, options.hideThreadFromDebugger);
            break;
        case Method::QueueUserAPC:
            result = InjectViaQueueUserAPC(target, path, log);
            break;
        case Method::ThreadHijack:
            result = InjectViaThreadHijack(target, path, log);
            break;
        case Method::ManualMap: {
            std::wstring summary;
            std::wstring manualError;
            if (ManualMapDll(target, file, pe, path, options.eraseHeaders, options.disableExceptionSupport,
                             options.disableSehValidation, log, summary, manualError)) {
                result = Ok(summary);
            } else {
                result = Fail(manualError);
            }
            break;
        }
    }

    if (result.ok && options.hideModule && options.method != Method::ManualMap) {
        std::vector<ModuleEntry> modules;
        uintptr_t moduleBase = 0;
        const std::wstring moduleName = BaseName(path);
        if (target.SnapshotModules(modules)) {
            for (const ModuleEntry& module : modules) {
                if (EqualsNoCase(module.name, moduleName)) {
                    moduleBase = module.base;
                    break;
                }
            }
        }
        if (moduleBase == 0) {
            result = Fail(moduleName + L" was injected, but its loaded module could not be located for hiding.");
        } else {
            std::wstring hideError;
            if (UnlinkModuleFromPeb(target, moduleBase, hideError)) {
                result.message += L" The module was hidden from the PEB loader lists.";
            } else {
                result = Fail(moduleName + L" was injected, but hiding the module failed: " + hideError);
            }
        }
    }

    if (result.ok) {
        return succeed(result.message);
    }
    return fail(result.message);
}
