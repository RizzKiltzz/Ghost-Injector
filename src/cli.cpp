#include "cli.h"

#include "injector.h"
#include "processes.h"

#include <cstdlib>

namespace {

const wchar_t kVersionLine[] = L"Ghost 1.0";

std::string WideToUtf8(const std::wstring& text) {
    if (text.empty()) {
        return std::string();
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr,
                                         nullptr);
    if (size <= 0) {
        return std::string();
    }
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

bool IsAllDigits(const std::wstring& text) {
    if (text.empty()) {
        return false;
    }
    for (const wchar_t c : text) {
        if (c < L'0' || c > L'9') {
            return false;
        }
    }
    return true;
}

std::wstring BuildArchLabel() {
    return kInjectorIs64 ? L"x64" : L"x86";
}

class CliOutput {
public:
    CliOutput() = default;
    ~CliOutput() {
        if (logHandle_ != nullptr && logHandle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(logHandle_);
        }
    }
    CliOutput(const CliOutput&) = delete;
    CliOutput& operator=(const CliOutput&) = delete;

    void DisableConsole() { noConsole_ = true; }

    void InitConsole() {
        if (noConsole_ || AttachConsole(ATTACH_PARENT_PROCESS) == FALSE) {
            return;
        }
        consoleHandle_ = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode = 0;
        console_ = consoleHandle_ != nullptr && consoleHandle_ != INVALID_HANDLE_VALUE &&
                   GetConsoleMode(consoleHandle_, &mode) != FALSE;
    }

    bool OpenLog(const std::wstring& path, std::wstring& err) {
        HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            err = L"Cannot create log file '" + path + L"': " + FormatWin32Error(GetLastError());
            return false;
        }
        logHandle_ = handle;
        const unsigned char bom[3] = {0xEF, 0xBB, 0xBF};
        DWORD written = 0;
        WriteFile(logHandle_, bom, sizeof(bom), &written, nullptr);
        return true;
    }

    void Line(const std::wstring& text) {
        std::wstring line = text + L"\r\n";
        if (consoleHandle_ != nullptr && consoleHandle_ != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            if (console_) {
                WriteConsoleW(consoleHandle_, line.c_str(), static_cast<DWORD>(line.size()), &written, nullptr);
            } else {
                const std::string utf8 = WideToUtf8(line);
                WriteFile(consoleHandle_, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
            }
        }
        if (logHandle_ != nullptr && logHandle_ != INVALID_HANDLE_VALUE) {
            const std::string utf8 = WideToUtf8(line);
            DWORD written = 0;
            WriteFile(logHandle_, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
        }
    }

    void Usage() {
        Line(kVersionLine + std::wstring(L" (") + BuildArchLabel() + L" CLI)");
        Line(L"Usage:");
        Line(L"  Ghost.exe --inject <pid|process name> <dll path> [--method crt|nt|apc|hijack|manual]");
        Line(L"             [--erase-headers] [--hide-module] [--hide-thread-from-debugger]");
        Line(L"             [--disable-exceptions] [--disable-seh-validation] [--log <file>]");
        Line(L"  Ghost.exe --list");
        Line(L"  Ghost.exe --help");
        Line(L"");
        Line(L"Methods:");
        Line(L"  crt      CreateRemoteThread + LoadLibraryW (default)");
        Line(L"  nt       NtCreateThreadEx + LoadLibraryW");
        Line(L"  apc      QueueUserAPC + LoadLibraryW on every thread (needs an alertable wait)");
        Line(L"  hijack   Thread hijack: suspend a thread, run LoadLibraryW on its stack, restore context");
        Line(L"  manual   Manual Map: map the PE image without the Windows loader");
        Line(L"");
        Line(L"Options:");
        Line(L"  --erase-headers   Manual Map only: zero the PE headers in the target before running the entry point");
        Line(L"  --hide-module     Remove the loaded module from the target's PEB loader lists after loading");
        Line(L"  --hide-thread-from-debugger  Create the remote thread with THREAD_CREATE_FLAGS_HIDE_FROM_DEBUGGER");
        Line(L"  --disable-exceptions         Manual Map only: do not register x64 unwind tables");
        Line(L"  --disable-seh-validation     Manual Map only: skip exception directory validation and unwind registration");
        Line(L"  --log <file>      Also write the UTF-8 log to <file>");
        Line(L"  --list            List running processes");
        Line(L"");
        Line(L"One Ghost.exe handles both architectures: this build injects its own architecture in-process and");
        Line(L"runs the embedded helper engine for the other one. The DLL must match the target architecture");
        Line(L"(x64 DLL for an x64 process, x86 DLL for an x86 process). Without arguments the GUI starts.");
    }

private:
    bool noConsole_ = false;
    HANDLE consoleHandle_ = nullptr;
    bool console_ = false;
    HANDLE logHandle_ = nullptr;
};

bool ResolveTarget(const std::wstring& spec, DWORD& pid, std::wstring& err) {
    if (IsAllDigits(spec)) {
        wchar_t* end = nullptr;
        const unsigned long long value = std::wcstoull(spec.c_str(), &end, 10);
        if (value == 0 || value > 0xFFFFFFFFull) {
            err = L"Invalid PID: " + spec;
            return false;
        }
        pid = static_cast<DWORD>(value);
        return true;
    }

    std::wstring wanted = ToLower(spec);
    if (wanted.size() < 4 || wanted.substr(wanted.size() - 4) != L".exe") {
        wanted += L".exe";
    }
    std::vector<ProcessEntry> processes;
    EnumerateProcesses(processes);
    std::vector<DWORD> supported;
    Arch unsupportedArch = Arch::Unknown;
    DWORD unsupportedPid = 0;
    for (const ProcessEntry& process : processes) {
        if (ToLower(process.name) != wanted) {
            continue;
        }
        if (process.arch == Arch::X64 || process.arch == Arch::X86) {
            supported.push_back(process.pid);
        } else if (unsupportedPid == 0) {
            unsupportedPid = process.pid;
            unsupportedArch = process.arch;
        }
    }
    if (supported.size() == 1) {
        pid = supported.front();
        return true;
    }
    if (supported.size() > 1) {
        std::wstring list;
        for (size_t i = 0; i < supported.size(); ++i) {
            list += (i == 0 ? L"" : L", ") + std::to_wstring(supported[i]);
        }
        err = L"Multiple processes named " + spec + L" are running (PIDs " + list + L"); pass one of the PIDs instead.";
        return false;
    }
    if (unsupportedPid != 0) {
        err = L"Process " + spec + L" (PID " + std::to_wstring(unsupportedPid) + L") is " + ArchName(unsupportedArch) +
              L"; only x64 and x86 targets are supported.";
        return false;
    }
    err = L"No running process named '" + spec + L"' was found. Use --list to see processes.";
    return false;
}

bool TryParsePid(const std::wstring& text, DWORD& pid) {
    if (!IsAllDigits(text)) {
        return false;
    }
    wchar_t* end = nullptr;
    const unsigned long long value = std::wcstoull(text.c_str(), &end, 10);
    if (value == 0 || value > 0xFFFFFFFFull) {
        return false;
    }
    pid = static_cast<DWORD>(value);
    return true;
}

}

int RunCli(int argc, wchar_t** argv) {
    CliOutput output;
    for (int i = 1; i < argc; ++i) {
        if (std::wstring(argv[i]) == L"--no-console") {
            output.DisableConsole();
            break;
        }
    }

    bool list = false;
    bool inject = false;
    bool eraseHeaders = false;
    bool hideModule = false;
    bool hideThreadFromDebugger = false;
    bool disableExceptionSupport = false;
    bool disableSehValidation = false;
    std::wstring target;
    std::wstring dllPath;
    std::wstring logPath;
    std::wstring methodText;
    bool hasMethod = false;

    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"--help" || arg == L"-h" || arg == L"/?" || arg == L"-?") {
            output.InitConsole();
            output.Usage();
            return 0;
        }
        if (arg == L"--list") {
            list = true;
            continue;
        }
        if (arg == L"--erase-headers") {
            eraseHeaders = true;
            continue;
        }
        if (arg == L"--hide-module") {
            hideModule = true;
            continue;
        }
        if (arg == L"--hide-thread-from-debugger") {
            hideThreadFromDebugger = true;
            continue;
        }
        if (arg == L"--disable-exceptions") {
            disableExceptionSupport = true;
            continue;
        }
        if (arg == L"--disable-seh-validation") {
            disableSehValidation = true;
            continue;
        }
        if (arg == L"--no-console") {
            continue;
        }
        if (arg == L"--inject") {
            if (inject) {
                output.InitConsole();
                output.Line(L"Error: --inject was given more than once.");
                return 1;
            }
            if (i + 2 >= argc) {
                output.InitConsole();
                output.Line(L"Error: --inject needs <pid|process name> and <dll path>.");
                return 1;
            }
            inject = true;
            target = argv[++i];
            dllPath = argv[++i];
            continue;
        }
        if (arg == L"--method") {
            if (i + 1 >= argc) {
                output.InitConsole();
                output.Line(L"Error: --method needs a value (crt, nt, apc, hijack, manual).");
                return 1;
            }
            hasMethod = true;
            methodText = argv[++i];
            continue;
        }
        if (arg == L"--log") {
            if (i + 1 >= argc) {
                output.InitConsole();
                output.Line(L"Error: --log needs a file path.");
                return 1;
            }
            logPath = argv[++i];
            continue;
        }
        output.InitConsole();
        output.Line(L"Error: unknown argument '" + arg + L"'.");
        output.Usage();
        return 1;
    }

    output.InitConsole();

    if (!logPath.empty()) {
        std::wstring error;
        if (!output.OpenLog(logPath, error)) {
            output.Line(L"Error: " + error);
            return 1;
        }
    }

    if (list) {
        std::vector<ProcessEntry> processes;
        if (!EnumerateProcesses(processes)) {
            output.Line(L"Error: cannot enumerate processes: " + FormatWin32Error(GetLastError()));
            return 1;
        }
        output.Line(kVersionLine + std::wstring(L" (") + BuildArchLabel() + L" build). Target architectures: x64 and x86.");
        output.Line(L"   PID  Arch   Process");
        for (const ProcessEntry& process : processes) {
            std::wstring pidText = std::to_wstring(process.pid);
            while (pidText.size() < 6) {
                pidText.insert(pidText.begin(), L' ');
            }
            std::wstring archText = ArchName(process.arch);
            while (archText.size() < 5) {
                archText += L' ';
            }
            const bool compatible = process.arch == Arch::X64 || process.arch == Arch::X86;
            output.Line(L" " + pidText + L"  " + archText + L"  " + process.name + (compatible ? L"" : L"  (incompatible)"));
        }
        return 0;
    }

    if (!inject) {
        output.Usage();
        return 1;
    }

    InjectOptions options{};
    if (hasMethod && !ParseMethod(methodText, options.method)) {
        output.Line(L"Error: unknown method '" + methodText + L"'. Use crt, nt, apc, hijack or manual.");
        return 1;
    }
    options.eraseHeaders = eraseHeaders;
    options.hideModule = hideModule;
    options.hideThreadFromDebugger = hideThreadFromDebugger;
    options.disableExceptionSupport = disableExceptionSupport;
    options.disableSehValidation = disableSehValidation;

    output.Line(kVersionLine + std::wstring(L" (") + BuildArchLabel() + L" CLI)");
    DWORD pid = 0;
    std::wstring error;
    if (!ResolveTarget(target, pid, error)) {
        output.Line(L"[-] " + error);
        return 1;
    }
    output.Line(L"Target PID: " + std::to_wstring(pid));

    const InjectResult result = InjectDll(pid, dllPath, options, [&output](const std::wstring& line) { output.Line(line); });
    return result.ok ? 0 : 1;
}
