#pragma once

#include "common.h"
#include "processes.h"
#include "settings.h"

bool ShowSettingsDialog(HWND owner, UINT dpi, Settings& settings, DWORD selectedPid, Arch selectedArch,
                        bool secureMode = false);

void ShowAdvancedSettingsDialog(HWND owner, UINT dpi, Settings& settings);

void ShowAdvancedScrambleDialog(HWND owner, UINT dpi, Settings& settings);

void ShowProcessInfoDialog(HWND owner, UINT dpi, DWORD pid, Arch arch);
