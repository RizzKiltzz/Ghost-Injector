#pragma once

#include "common.h"
#include "injector.h"
#include "processes.h"
#include "settings.h"

#include <commctrl.h>
#include <shellapi.h>
#include <windowsx.h>

#include <string>
#include <thread>
#include <vector>

constexpr int kClientWidth = 560;
constexpr int kClientHeight = 390;

constexpr UINT kMsgDone = WM_APP + 2;

enum ControlId : int {
    IDC_PROCESS = 100,
    IDC_REFRESH = 101,
    IDC_DLL_LIST = 102,
    IDC_ADD = 103,
    IDC_REMOVE = 104,
    IDC_CLEAR = 105,
    IDC_METHOD = 106,
    IDC_ERASE = 107,
    IDC_CLOSE_AFTER = 108,
    IDC_INJECT = 109,
    IDC_TOGGLE_DLL = 125,
    IDC_ABOUT = 128,
    IDC_HELP_BUTTON = 129,
    IDC_SETTINGS = 130,
};

struct DllItem {
    std::wstring path;
    std::wstring name;
    bool enabled = true;
};

struct GuiState {
    HWND window = nullptr;
    HWND processCombo = nullptr;
    HWND refreshButton = nullptr;
    HWND dllList = nullptr;
    HWND addButton = nullptr;
    HWND toggleDllButton = nullptr;
    HWND removeButton = nullptr;
    HWND clearButton = nullptr;
    HWND methodCombo = nullptr;
    HWND eraseCheck = nullptr;
    HWND closeCheck = nullptr;
    HWND injectButton = nullptr;
    HWND aboutButton = nullptr;
    HWND helpButton = nullptr;
    HWND settingsButton = nullptr;

    HFONT uiFont = nullptr;
    HFONT semiboldFont = nullptr;
    HFONT italicFont = nullptr;
    HFONT boldFont = nullptr;

    HBRUSH whiteBrush = nullptr;

    std::wstring processText;
    int processCaret = 0;
    bool processAllSelected = false;
    bool processCaretOn = true;

    HICON headerIcon = nullptr;
    HICON bigIcon = nullptr;
    HICON smallIcon = nullptr;
    HICON processIcon = nullptr;
    std::wstring processIconPath;

    HBITMAP backgroundBitmap = nullptr;
    HBITMAP paintBitmap = nullptr;
    HDC backgroundDc = nullptr;
    HDC paintDc = nullptr;

    std::vector<DllItem> dlls;
    std::vector<Arch> comboArchs;

    DWORD selectedPid = 0;
    Arch selectedArch = Arch::Unknown;

    bool eraseChecked = false;
    bool closeChecked = false;
    bool injecting = false;
    std::thread worker;

    Settings settings;
    bool secureMode = false;

    bool autoInjectArmed = false;
    std::wstring autoInjectExe;
    std::vector<std::wstring> autoInjectPaths;
    InjectOptions autoInjectOptions;
    ScrambleOptions autoInjectScramble;
    std::vector<DWORD> autoInjectSeen;

    UINT dpi = 96;

    int S(int value) const {
        return MulDiv(value, static_cast<int>(dpi), 96);
    }
};

inline bool ProcessFieldIsDark(const GuiState& state) {
    const COLORREF c = state.settings.textColor;
    return (GetRValue(c) * 299 + GetGValue(c) * 587 + GetBValue(c) * 114) / 1000 > 150;
}

inline COLORREF ProcessFieldColor(const GuiState& state) {
    return ProcessFieldIsDark(state) ? RGB(45, 48, 57) : RGB(253, 253, 252);
}

void PaintMainWindow(GuiState& state, HDC dc);
void DrawOwnedControl(GuiState& state, const DRAWITEMSTRUCT* item);
void AttachListBackdrop(GuiState& state);
void ProcessFieldEdited(GuiState& state);

void ReplaceDllAt(GuiState& state, int index);
