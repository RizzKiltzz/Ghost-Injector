#pragma once

#include "common.h"

#include <string>

void ShowResultDialog(HWND owner, UINT dpi, bool success, const std::wstring& heading, const std::wstring& detail);
