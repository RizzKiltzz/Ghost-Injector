#include "helper.h"

#include "../res/jax_resources.h"
#include "pe.h"

#include <cstdlib>

namespace {

std::wstring Utf8ToWide(const uint8_t* data, size_t size) {
    if (size == 0) {
        return std::wstring();
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(data), static_cast<int>(size),
                                           nullptr, 0);
    if (needed <= 0) {
        return std::wstring();
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(data), static_cast<int>(size), out.data(), needed);
    return out;
}

bool StartsWith(const std::wstring& text, const wchar_t* prefix) {
    return text.rfind(prefix, 0) == 0;
}

bool FileHasSize(const std::wstring& path, DWORD size) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
        return false;
    }
    return data.nFileSizeHigh == 0 && data.nFileSizeLow == size;
}

struct HelperResultLines {
    std::vector<std::wstring> forwarded;
    std::wstring resultLine;
};

HelperResultLines SplitHelperLog(const std::vector<uint8_t>& bytes) {
    HelperResultLines out;
    size_t offset = 0;
    if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) {
        offset = 3;
    }
    const std::wstring text = Utf8ToWide(bytes.data() + offset, bytes.size() - offset);
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring::npos) {
            end = text.size();
        }
        std::wstring line = text.substr(start, end - start);
        if (!line.empty() && line.back() == L'\r') {
            line.pop_back();
        }
        start = end + 1;
        if (line.empty()) {
            continue;
        }
        if (StartsWith(line, L"[+]") || StartsWith(line, L"[-]")) {
            out.resultLine = line;
            continue;
        }
        if (StartsWith(line, L"Ghost ") || StartsWith(line, L"Target PID:") || StartsWith(line, L"DLL:") ||
            StartsWith(line, L"Method:") || StartsWith(line, L"Target:")) {
            continue;
        }
        out.forwarded.push_back(line);
    }
    return out;
}

}

const wchar_t* MethodKey(Method method) {
    switch (method) {
        case Method::CreateRemoteThread: return L"crt";
        case Method::NtCreateThreadEx: return L"nt";
        case Method::QueueUserAPC: return L"apc";
        case Method::ThreadHijack: return L"hijack";
        case Method::ManualMap: return L"manual";
    }
    return L"crt";
}

bool EmbeddedHelperAvailable() {
    return FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_EMBEDDED_HELPER), RT_RCDATA) != nullptr;
}

InjectResult RunEmbeddedHelper(DWORD pid, const std::wstring& dllPath, Arch targetArch, const InjectOptions& options,
                               const LogFn& log) {
    const auto fail = [](std::wstring message) {
        InjectResult result;
        result.ok = false;
        result.message = std::move(message);
        return result;
    };
    const auto emit = [&](const std::wstring& line) {
        if (log) {
            log(line);
        }
    };

    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_EMBEDDED_HELPER), RT_RCDATA);
    if (resource == nullptr) {
        return fail(std::wstring(L"This Ghost build contains only the ") + (kInjectorIs64 ? L"x64" : L"x86") +
                    L" engine, so it cannot inject into a " + ArchName(targetArch) + L" target.");
    }
    const DWORD helperSize = SizeofResource(nullptr, resource);
    HGLOBAL loaded = LoadResource(nullptr, resource);
    void* helperData = loaded != nullptr ? LockResource(loaded) : nullptr;
    if (helperSize == 0 || helperData == nullptr) {
        return fail(L"The embedded helper engine resource cannot be read.");
    }

    const std::wstring archTag = ArchName(targetArch);
    wchar_t tempBuffer[MAX_PATH] = {};
    const DWORD tempLength = GetTempPathW(MAX_PATH, tempBuffer);
    if (tempLength == 0 || tempLength >= MAX_PATH) {
        return fail(L"Cannot resolve the temporary directory: " + FormatWin32Error(GetLastError()));
    }
    const std::wstring directory = std::wstring(tempBuffer) + L"Ghost";
    CreateDirectoryW(directory.c_str(), nullptr);
    const std::wstring helperPath = directory + L"\\ghost-helper-" + archTag + L".exe";

    if (!FileHasSize(helperPath, helperSize)) {
        const std::wstring tempPath = helperPath + L".tmp";
        UniqueHandle file(CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                      nullptr));
        if (!file) {
            return fail(L"Cannot write the embedded helper engine to " + tempPath + L": " +
                        FormatWin32Error(GetLastError()));
        }
        DWORD written = 0;
        const bool wrote = WriteFile(file.get(), helperData, helperSize, &written, nullptr) != FALSE &&
                           written == helperSize && FlushFileBuffers(file.get()) != FALSE;
        const DWORD writeError = wrote ? 0 : GetLastError();
        file.reset();
        if (!wrote) {
            DeleteFileW(tempPath.c_str());
            return fail(L"Cannot write the embedded helper engine to " + tempPath + L": " +
                        FormatWin32Error(writeError));
        }
        if (!MoveFileExW(tempPath.c_str(), helperPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            const DWORD moveError = GetLastError();
            DeleteFileW(tempPath.c_str());
            if (!FileHasSize(helperPath, helperSize)) {
                return fail(L"Cannot place the embedded helper engine at " + helperPath + L": " +
                            FormatWin32Error(moveError));
            }
        }
    }

    static LONG counter = 0;
    const std::wstring logPath = directory + L"\\helper-log-" + std::to_wstring(pid) + L"-" +
                                 std::to_wstring(GetCurrentProcessId()) + L"-" +
                                 std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(InterlockedIncrement(&counter)) +
                                 L".log";

    std::wstring commandLine = L"\"" + helperPath + L"\" --inject " + std::to_wstring(pid) + L" \"" + dllPath +
                               L"\" --method " + MethodKey(options.method);
    if (options.method == Method::ManualMap && options.eraseHeaders) {
        commandLine += L" --erase-headers";
    }
    if (options.hideModule) {
        commandLine += L" --hide-module";
    }
    if (options.hideThreadFromDebugger) {
        commandLine += L" --hide-thread-from-debugger";
    }
    if (options.disableExceptionSupport) {
        commandLine += L" --disable-exceptions";
    }
    if (options.disableSehValidation) {
        commandLine += L" --disable-seh-validation";
    }
    commandLine += L" --log \"" + logPath + L"\" --no-console";
    std::vector<wchar_t> mutableCommand(commandLine.begin(), commandLine.end());
    mutableCommand.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION processInfo{};
    if (!CreateProcessW(helperPath.c_str(), mutableCommand.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        nullptr, &startup, &processInfo)) {
        return fail(L"Cannot start the embedded " + archTag + L" helper: " + FormatWin32Error(GetLastError()));
    }
    UniqueHandle process(processInfo.hProcess);
    UniqueHandle thread(processInfo.hThread);

    emit(L"Running the embedded " + archTag + L" helper process for this target.");
    const DWORD wait = WaitForSingleObject(process.get(), 120000);
    bool timedOut = wait == WAIT_TIMEOUT;
    DWORD exitCode = 1;
    if (timedOut) {
        TerminateProcess(process.get(), 1);
        WaitForSingleObject(process.get(), 5000);
    } else if (wait == WAIT_OBJECT_0) {
        GetExitCodeProcess(process.get(), &exitCode);
    }

    std::vector<uint8_t> logBytes;
    std::wstring readError;
    const bool hasLog = ReadFileBytes(logPath, logBytes, readError);
    DeleteFileW(logPath.c_str());

    if (hasLog) {
        const HelperResultLines parsed = SplitHelperLog(logBytes);
        for (const std::wstring& line : parsed.forwarded) {
            emit(line);
        }
        if (!parsed.resultLine.empty()) {
            const bool helperOk = StartsWith(parsed.resultLine, L"[+]");
            const std::wstring message = parsed.resultLine.substr(4);
            InjectResult result;
            result.ok = helperOk && exitCode == 0 && !timedOut;
            result.message = message;
            return result;
        }
    }

    if (timedOut) {
        return fail(L"Timed out after 120 s waiting for the embedded " + archTag + L" helper.");
    }
    if (!hasLog) {
        return fail(L"The embedded " + archTag + L" helper exited with code " + HexValue(exitCode) +
                    L" and left no log (" + readError + L").");
    }
    return fail(L"The embedded " + archTag + L" helper exited with code " + HexValue(exitCode) +
                L" without reporting a result.");
}
