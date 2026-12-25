#pragma once

#include "common.h"
#include "pe.h"
#include "target_process.h"

bool ManualMapDll(const TargetProcess& target, const std::vector<uint8_t>& file, const PeInfo& pe,
                  const std::wstring& dllPath, bool eraseHeaders, bool disableExceptionSupport, bool disableSehValidation,
                  const LogFn& log, std::wstring& summary, std::wstring& err);
