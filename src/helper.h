#pragma once

#include "common.h"
#include "injector.h"
#include "processes.h"

const wchar_t* MethodKey(Method method);
bool EmbeddedHelperAvailable();
InjectResult RunEmbeddedHelper(DWORD pid, const std::wstring& dllPath, Arch targetArch, const InjectOptions& options,
                               const LogFn& log);
