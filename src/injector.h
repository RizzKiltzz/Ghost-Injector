#pragma once

#include "common.h"

enum class Method {
    CreateRemoteThread = 0,
    NtCreateThreadEx,
    QueueUserAPC,
    ThreadHijack,
    ManualMap,
};

const wchar_t* MethodName(Method method);
bool ParseMethod(const std::wstring& text, Method& out);

struct InjectOptions {
    Method method = Method::CreateRemoteThread;
    bool eraseHeaders = false;
    bool hideModule = false;
    bool hideThreadFromDebugger = false;
    bool disableExceptionSupport = false;
    bool disableSehValidation = false;
};

struct InjectResult {
    bool ok = false;
    std::wstring message;
};

InjectResult InjectDll(DWORD pid, const std::wstring& dllPath, const InjectOptions& options, const LogFn& log);
