#pragma once

#include "common.h"

struct PeInfo {
    WORD machine = 0;
    bool is64 = false;
    bool isDll = false;
    DWORD sizeOfImage = 0;
    DWORD sizeOfHeaders = 0;
    uint64_t imageBase = 0;
    DWORD entryPointRva = 0;
    WORD sectionCount = 0;
    DWORD sectionAlignment = 0;
};

bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>& out, std::wstring& err);

bool ParsePeHeaders(const std::vector<uint8_t>& data, PeInfo& info, std::wstring& err);
