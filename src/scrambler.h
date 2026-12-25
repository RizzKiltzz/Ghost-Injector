#pragma once

#include "common.h"
#include "settings.h"

bool ScrambleDllFile(const std::wstring& sourcePath, const ScrambleOptions& options, std::vector<uint8_t>& out,
                     std::wstring& error);

bool WriteDllFile(const std::wstring& path, const std::vector<uint8_t>& bytes, std::wstring& error);
