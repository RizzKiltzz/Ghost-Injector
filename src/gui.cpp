#include "gui_internal.h"

#include "background.h"
#include "gui.h"
#include "result_dialog.h"
#include "scrambler.h"
#include "settings.h"
#include "settings_dialog.h"

#include <algorithm>
#include <cerrno>
#include <commdlg.h>
#include <cstring>
#include <cwctype>
#include <memory>
#include <objidl.h>
#include <shellapi.h>

namespace Gdiplus {
using std::max;
using std::min;
}
#include <gdiplus.h>

namespace {

const wchar_t kWindowClass[] = L"GhostMainWindow";
const wchar_t kWindowTitle[] = L"Ghost 1.0";

const wchar_t* const kMethodLabels[] = {
    L"CreateRemoteThread",
    L"NtCreateThreadEx",
    L"QueueUserAPC",
    L"Thread Hijack",
    L"Manual Map",
};

struct DoneInfo {
    bool allOk = false;
    size_t total = 0;
    size_t succeeded = 0;
    DWORD pid = 0;
    std::wstring targetName;
    std::wstring failureDetail;
};

HFONT CreateUiFont(UINT dpi, int pointSize, int weight, bool italic, const wchar_t* face) {
    LOGFONTW font{};
    font.lfHeight = -MulDiv(pointSize, static_cast<int>(dpi), 72);
    font.lfWeight = weight;
    font.lfItalic = italic ? TRUE : FALSE;
    font.lfCharSet = DEFAULT_CHARSET;
    font.lfQuality = CLEARTYPE_QUALITY;
    wcsncpy_s(font.lfFaceName, face, _TRUNCATE);
    return CreateFontIndirectW(&font);
}

void SetControlEnabled(HWND hwnd, bool enabled) {
    if (hwnd == nullptr) {
        return;
    }
    const bool current = IsWindowEnabled(hwnd) != FALSE;
    if (current != enabled) {
        EnableWindow(hwnd, enabled ? TRUE : FALSE);
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

Method EffectiveMethod(const Settings& settings) {
    return settings.stealthInject ? Method::ManualMap : settings.method;
}

bool EffectiveErase(const Settings& settings) {
    return EffectiveMethod(settings) == Method::ManualMap && (settings.erasePe || settings.stealthInject);
}

ScrambleOptions ActiveScramble(const Settings& settings) {
    return settings.scramblePreset == ScramblePreset::Custom ? settings.scramble
                                                             : ScrambleOptionsForPreset(settings.scramblePreset);
}

InjectOptions BuildInjectOptions(const GuiState& state) {
    InjectOptions options;
    options.method = EffectiveMethod(state.settings);
    options.eraseHeaders = EffectiveErase(state.settings);
    options.hideModule = state.settings.hideModule;
    options.hideThreadFromDebugger = state.settings.hideThreadFromDebugger;
    options.disableExceptionSupport = state.settings.disableExceptionSupport;
    options.disableSehValidation = state.settings.disableSehValidation;
    return options;
}

void UpdateControlStates(GuiState& state) {
    const bool idle = !state.injecting;
    const bool stealth = state.settings.stealthInject;
    const Method method = EffectiveMethod(state.settings);
    const bool manual = method == Method::ManualMap;
    state.eraseChecked = EffectiveErase(state.settings);
    state.closeChecked = state.settings.closeOnInject;
    const bool hasDlls = !state.dlls.empty();
    SetControlEnabled(state.processCombo, idle);
    SetControlEnabled(state.refreshButton, idle);
    SetControlEnabled(state.dllList, idle);
    SetControlEnabled(state.addButton, idle);
    SetControlEnabled(state.toggleDllButton, idle && hasDlls);
    SetControlEnabled(state.removeButton, idle && hasDlls);
    SetControlEnabled(state.clearButton, idle && hasDlls);
    SetControlEnabled(state.methodCombo, idle && !stealth);
    SetControlEnabled(state.closeCheck, idle);
    SetControlEnabled(state.eraseCheck, idle && manual && !stealth);
    SetControlEnabled(state.injectButton, idle);
    SetControlEnabled(state.settingsButton, idle);
    if (state.eraseCheck != nullptr) {
        InvalidateRect(state.eraseCheck, nullptr, FALSE);
    }
    if (state.closeCheck != nullptr) {
        InvalidateRect(state.closeCheck, nullptr, FALSE);
    }
}

void SyncControlsFromSettings(GuiState& state) {
    if (state.methodCombo != nullptr) {
        const int method = static_cast<int>(EffectiveMethod(state.settings));
        SendMessageW(state.methodCombo, CB_SETCURSEL, static_cast<WPARAM>(method), 0);
        InvalidateRect(state.methodCombo, nullptr, FALSE);
    }
    UpdateControlStates(state);
}

void RebuildBackground(GuiState& state) {
    const int width = state.S(kClientWidth);
    const int height = state.S(kClientHeight);
    HBITMAP bitmap =
        LoadEmbeddedBackground(width, height, state.settings.backgroundColor1, state.settings.backgroundColor2);
    if (bitmap == nullptr) {
        return;
    }
    if (state.backgroundDc == nullptr) {
        state.backgroundDc = CreateCompatibleDC(nullptr);
    }
    if (state.backgroundDc == nullptr) {
        DeleteObject(bitmap);
        return;
    }
    HBITMAP previous = state.backgroundBitmap;
    SelectObject(state.backgroundDc, bitmap);
    state.backgroundBitmap = bitmap;
    if (previous != nullptr) {
        DeleteObject(previous);
    }
}

struct ResolvedProcess {
    DWORD pid = 0;
    Arch arch = Arch::Unknown;
};

std::wstring TrimSpaces(const std::wstring& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && iswspace(text[begin]) != 0) {
        ++begin;
    }
    while (end > begin && iswspace(text[end - 1]) != 0) {
        --end;
    }
    return text.substr(begin, end - begin);
}

bool ParseProcessIdText(const std::wstring& text, DWORD& pid) {
    if (text.empty()) {
        return false;
    }
    wchar_t* end = nullptr;
    errno = 0;
    const unsigned long long value = std::wcstoull(text.c_str(), &end, 0);
    if (end == text.c_str() || errno != 0) {
        return false;
    }
    while (*end != L'\0' && iswspace(*end) != 0) {
        ++end;
    }
    if (*end != L'\0' || value == 0 || value > 0xFFFFFFFFull) {
        return false;
    }
    pid = static_cast<DWORD>(value);
    return true;
}

ResolvedProcess ResolveProcessText(const std::wstring& raw) {
    ResolvedProcess result;
    const std::wstring text = TrimSpaces(raw);
    if (text.empty()) {
        return result;
    }
    std::vector<ProcessEntry> processes;
    if (!EnumerateProcesses(processes)) {
        return result;
    }
    const auto byPid = [&processes](DWORD pid) {
        ResolvedProcess found;
        for (const ProcessEntry& process : processes) {
            if (process.pid == pid) {
                found.pid = process.pid;
                found.arch = process.arch;
                break;
            }
        }
        return found;
    };

    DWORD numericPid = 0;
    if (ParseProcessIdText(text, numericPid)) {
        return byPid(numericPid);
    }
    const size_t pidMarker = text.rfind(L"PID ");
    if (pidMarker != std::wstring::npos) {
        std::wstring digits;
        for (size_t i = pidMarker + 4; i < text.size() && iswdigit(text[i]) != 0; ++i) {
            digits += text[i];
        }
        if (!digits.empty()) {
            const ResolvedProcess parsed = byPid(static_cast<DWORD>(std::wcstoul(digits.c_str(), nullptr, 10)));
            if (parsed.pid != 0) {
                return parsed;
            }
        }
    }

    std::wstring wanted = text;
    for (wchar_t& ch : wanted) {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    DWORD bestPid = 0;
    for (const ProcessEntry& process : processes) {
        if (process.arch != Arch::X64 && process.arch != Arch::X86) {
            continue;
        }
        std::wstring name = process.name;
        for (wchar_t& ch : name) {
            ch = static_cast<wchar_t>(towlower(ch));
        }
        if (name == wanted && process.pid > bestPid) {
            bestPid = process.pid;
            result.pid = process.pid;
            result.arch = process.arch;
        }
    }
    return result;
}

HICON ExtractProcessIcon(const std::wstring& imagePath, int size) {
    if (imagePath.empty() || size <= 0) {
        return nullptr;
    }
    HICON icon = nullptr;
    UINT iconId = 0;
    if (PrivateExtractIconsW(imagePath.c_str(), 0, size, size, &icon, &iconId, 1, 0) == 0 || icon == nullptr) {
        icon = nullptr;
        SHFILEINFOW info{};
        if (SHGetFileInfoW(imagePath.c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON) != 0) {
            icon = info.hIcon;
        }
    }
    return icon;
}

void UpdateProcessIcon(GuiState& state) {
    std::wstring imagePath;
    if (state.selectedPid != 0) {
        GetProcessImagePath(state.selectedPid, imagePath);
    }
    if (imagePath == state.processIconPath) {
        return;
    }
    if (state.processIcon != nullptr) {
        DestroyIcon(state.processIcon);
        state.processIcon = nullptr;
    }
    state.processIconPath = imagePath;
    if (!imagePath.empty()) {
        state.processIcon = ExtractProcessIcon(imagePath, state.S(44));
    }
}

void ApplySelection(GuiState& state, DWORD pid, Arch arch) {
    state.selectedPid = pid;
    state.selectedArch = pid == 0 ? Arch::Unknown : arch;
    UpdateProcessIcon(state);
    if (state.window != nullptr) {
        RECT header{state.S(20), state.S(20), state.S(544), state.S(86)};
        InvalidateRect(state.window, &header, FALSE);
    }
}

bool SelectedProcessLabel(const GuiState& state, std::wstring& label) {
    label.clear();
    if (state.processCombo == nullptr) {
        return false;
    }
    const LRESULT index = SendMessageW(state.processCombo, CB_GETCURSEL, 0, 0);
    if (index < 0) {
        return false;
    }
    wchar_t buffer[512] = {};
    if (SendMessageW(state.processCombo, CB_GETLBTEXT, static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(buffer)) ==
        CB_ERR) {
        return false;
    }
    label = buffer;
    return true;
}

ResolvedProcess ResolveCurrentSelection(const GuiState& state) {
    ResolvedProcess result;
    const std::wstring text = TrimSpaces(state.processText);
    if (!text.empty()) {
        return ResolveProcessText(text);
    }
    if (state.processCombo == nullptr) {
        return result;
    }
    const LRESULT index = SendMessageW(state.processCombo, CB_GETCURSEL, 0, 0);
    if (index < 0) {
        return result;
    }
    const LRESULT data = SendMessageW(state.processCombo, CB_GETITEMDATA, static_cast<WPARAM>(index), 0);
    if (data != CB_ERR && data != static_cast<LRESULT>(-1)) {
        result.pid = static_cast<DWORD>(data);
    }
    if (static_cast<size_t>(index) < state.comboArchs.size()) {
        result.arch = state.comboArchs[static_cast<size_t>(index)];
    }
    if (result.pid == 0) {
        result.arch = Arch::Unknown;
    }
    return result;
}

void UpdateSelectionInfo(GuiState& state) {
    const ResolvedProcess match = ResolveCurrentSelection(state);
    ApplySelection(state, match.pid, match.arch);
}

void RefreshProcesses(GuiState& state) {
    const DWORD previousPid = state.selectedPid;
    std::vector<ProcessEntry> processes;
    EnumerateProcesses(processes);

    SendMessageW(state.processCombo, CB_RESETCONTENT, 0, 0);
    state.comboArchs.clear();

    int restoreIndex = -1;
    std::wstring restoreLabel;
    for (const ProcessEntry& process : processes) {
        if (process.arch != Arch::X64 && process.arch != Arch::X86) {
            continue;
        }
        const std::wstring label = process.name + L"  [" + ArchName(process.arch) + L", PID " +
                                   std::to_wstring(process.pid) + L"]";
        const LRESULT index = SendMessageW(state.processCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        if (index == CB_ERR || index == CB_ERRSPACE) {
            continue;
        }
        SendMessageW(state.processCombo, CB_SETITEMDATA, static_cast<WPARAM>(index), static_cast<LPARAM>(process.pid));
        state.comboArchs.push_back(process.arch);
        if (process.pid == previousPid) {
            restoreIndex = static_cast<int>(index);
            restoreLabel = label;
        }
    }
    if (restoreIndex >= 0) {
        SendMessageW(state.processCombo, CB_SETCURSEL, static_cast<WPARAM>(restoreIndex), 0);
        state.processText = restoreLabel;
        state.processCaret = static_cast<int>(restoreLabel.size());
        state.processAllSelected = false;
    }
    InvalidateRect(state.processCombo, nullptr, FALSE);
    UpdateSelectionInfo(state);
}

std::wstring FullPathOf(const std::wstring& rawPath) {
    if (rawPath.empty()) {
        return rawPath;
    }
    std::vector<wchar_t> buffer(32768, L'\0');
    const DWORD length = GetFullPathNameW(rawPath.c_str(), static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
    if (length == 0 || length >= static_cast<DWORD>(buffer.size())) {
        return rawPath;
    }
    return std::wstring(buffer.data(), length);
}

bool HasDllExtension(const std::wstring& name) {
    return name.size() >= 4 && EqualsNoCase(name.substr(name.size() - 4), L".dll");
}

void AddDllFile(GuiState& state, const std::wstring& rawPath) {
    const std::wstring path = FullPathOf(rawPath);
    const std::wstring name = BaseName(path);
    if (!HasDllExtension(name)) {
        return;
    }
    for (const DllItem& item : state.dlls) {
        if (EqualsNoCase(item.path, path)) {
            return;
        }
    }
    state.dlls.push_back(DllItem{path, name, true});
    SendMessageW(state.dllList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
    SendMessageW(state.dllList, LB_SETCURSEL, static_cast<WPARAM>(state.dlls.size() - 1), 0);
    InvalidateRect(state.dllList, nullptr, TRUE);
    UpdateControlStates(state);
}

bool PickDllFile(GuiState& state, const std::wstring& initialPath, const wchar_t* title, std::wstring& chosen) {
    std::vector<wchar_t> file(32768, L'\0');
    if (!initialPath.empty()) {
        const std::wstring name = BaseName(initialPath);
        wcsncpy_s(file.data(), file.size(), name.c_str(), _TRUNCATE);
    }
    std::wstring directory;
    if (!initialPath.empty()) {
        const size_t slash = initialPath.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            directory = initialPath.substr(0, slash);
        }
    }

    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = state.window;
    dialog.lpstrFilter = L"DLL files (*.dll)\0*.dll\0All files (*.*)\0*.*\0";
    dialog.lpstrFile = file.data();
    dialog.nMaxFile = static_cast<DWORD>(file.size());
    dialog.lpstrInitialDir = directory.empty() ? nullptr : directory.c_str();
    dialog.lpstrTitle = title;
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&dialog) == FALSE) {
        return false;
    }
    chosen = file.data();
    return true;
}

void BrowseAddDll(GuiState& state) {
    std::wstring chosen;
    if (!PickDllFile(state, std::wstring(), L"Add DLL", chosen)) {
        return;
    }
    AddDllFile(state, chosen);
}

void ToggleSelectedDll(GuiState& state) {
    const LRESULT selection = SendMessageW(state.dllList, LB_GETCURSEL, 0, 0);
    if (selection < 0 || static_cast<size_t>(selection) >= state.dlls.size()) {
        return;
    }
    DllItem& item = state.dlls[static_cast<size_t>(selection)];
    item.enabled = !item.enabled;
    InvalidateRect(state.dllList, nullptr, FALSE);
}

void RemoveSelectedDll(GuiState& state) {
    const LRESULT selection = SendMessageW(state.dllList, LB_GETCURSEL, 0, 0);
    if (selection < 0 || static_cast<size_t>(selection) >= state.dlls.size()) {
        return;
    }
    const size_t index = static_cast<size_t>(selection);
    state.dlls.erase(state.dlls.begin() + static_cast<std::ptrdiff_t>(index));
    SendMessageW(state.dllList, LB_DELETESTRING, static_cast<WPARAM>(index), 0);
    if (!state.dlls.empty()) {
        const LRESULT next = index < state.dlls.size() ? static_cast<LRESULT>(index)
                                                       : static_cast<LRESULT>(state.dlls.size() - 1);
        SendMessageW(state.dllList, LB_SETCURSEL, static_cast<WPARAM>(next), 0);
    }
    InvalidateRect(state.dllList, nullptr, TRUE);
    UpdateControlStates(state);
}

void ClearDlls(GuiState& state) {
    state.dlls.clear();
    SendMessageW(state.dllList, LB_RESETCONTENT, 0, 0);
    InvalidateRect(state.dllList, nullptr, TRUE);
    UpdateControlStates(state);
}

void ShowAbout(GuiState& state) {
    MessageBoxW(state.window,
                L"Ghost 1.0\n"
                L"A lightweight DLL injector for x64 and x86 processes.\n\n"
                L"One executable carries both engines: the engine matching this build runs in-process, "
                L"and the other architecture is provided by a helper engine embedded in Ghost.exe.",
                L"About Ghost", MB_OK | MB_ICONINFORMATION);
}

void ShowHelp(GuiState& state) {
    MessageBoxW(state.window,
                L"1. Pick a target process from the list, or type its exact image name with .exe "
                L"(for example RustClient.exe) into the process field.\n"
                L"2. Add one or more DLLs with Add DLL, or drop .dll files onto the window.\n"
                L"3. Choose a method. Erase PE headers works with Manual Map only.\n"
                L"4. Click Inject.\n\n"
                L"Settings opens the full option set: injection method, scrambling presets, delays, "
                L"Auto Inject, Close on inject, Stealth Inject, Erase PE, Hide Module, theme colors and tools "
                L"to view process modules and threads, scramble a DLL to a file, or start a new Ghost window "
                L"in Secure Mode. The Advanced buttons open the detailed switches.\n\n"
                L"The DLL architecture must match the target process: x64 DLL for an x64 process, "
                L"x86 DLL for an x86 process. Click the \"...\" on a DLL row to replace that file, "
                L"or use Enable / Disable to skip a row without removing it.",
                L"Ghost help", MB_OK | MB_ICONINFORMATION);
}

constexpr UINT_PTR kAutoInjectTimer = 1;

std::wstring PrepareScrambleDirectory(std::wstring& error) {
    std::vector<wchar_t> temp(MAX_PATH + 2, L'\0');
    const DWORD length = GetTempPathW(static_cast<DWORD>(temp.size()), temp.data());
    if (length == 0 || static_cast<size_t>(length) >= temp.size()) {
        error = L"Cannot locate the temporary folder.";
        return std::wstring();
    }
    std::wstring base(temp.data(), length);
    if (!base.empty() && base.back() != L'\\') {
        base += L'\\';
    }
    const std::wstring ghost = base + L"Ghost";
    const std::wstring scramble = ghost + L"\\scramble";
    CreateDirectoryW(ghost.c_str(), nullptr);
    if (CreateDirectoryW(scramble.c_str(), nullptr) == FALSE && GetLastError() != ERROR_ALREADY_EXISTS) {
        error = L"Cannot create the scratch folder: " + FormatWin32Error(GetLastError());
        return std::wstring();
    }
    return scramble;
}

void StartInjection(GuiState& state, DWORD pid, const std::vector<std::wstring>& paths, const InjectOptions& options,
                    int injectDelayMs, int delayBetweenMs, const ScrambleOptions& scramble) {
    state.injecting = true;
    UpdateControlStates(state);
    GuiState* target = &state;
    state.worker = std::thread([target, pid, paths, options, injectDelayMs, delayBetweenMs, scramble]() {
        auto* done = new DoneInfo{};
        done->pid = pid;
        done->total = paths.size();
        std::wstring imagePath;
        done->targetName = GetProcessImagePath(pid, imagePath) ? BaseName(imagePath) : L"the target process";
        const bool scrambleActive = scramble.any();
        std::wstring scrambleDir;
        std::wstring scrambleError;
        if (scrambleActive) {
            scrambleDir = PrepareScrambleDirectory(scrambleError);
        }
        if (scrambleActive && scrambleDir.empty()) {
            done->failureDetail = scrambleError;
        } else {
            if (injectDelayMs > 0) {
                Sleep(static_cast<DWORD>(injectDelayMs));
            }
            size_t index = 0;
            for (const std::wstring& path : paths) {
                ++index;
                if (index > 1 && delayBetweenMs > 0) {
                    Sleep(static_cast<DWORD>(delayBetweenMs));
                }
                InjectResult result;
                if (scrambleActive) {
                    std::vector<uint8_t> bytes;
                    std::wstring error;
                    if (!ScrambleDllFile(path, scramble, bytes, error)) {
                        result.ok = false;
                        result.message = error.empty() ? L"The DLL could not be scrambled." : error;
                    } else {
                        const std::wstring tempPath = scrambleDir + L"\\ghost-scrambled-" +
                                                      std::to_wstring(GetCurrentProcessId()) + L"-" +
                                                      std::to_wstring(GetTickCount64()) + L"-" +
                                                      std::to_wstring(index) + L".dll";
                        if (!WriteDllFile(tempPath, bytes, error)) {
                            result.ok = false;
                            result.message =
                                error.empty() ? L"The scrambled DLL could not be written." : error;
                        } else {
                            result = InjectDll(pid, tempPath, options, [](const std::wstring&) {});
                            DeleteFileW(tempPath.c_str());
                        }
                    }
                } else {
                    result = InjectDll(pid, path, options, [](const std::wstring&) {});
                }
                if (result.ok) {
                    ++done->succeeded;
                } else {
                    if (!done->failureDetail.empty()) {
                        done->failureDetail += L"\n";
                    }
                    done->failureDetail += BaseName(path) + L": " + result.message;
                }
            }
        }
        done->allOk = done->succeeded == done->total;
        if (PostMessageW(target->window, kMsgDone, 0, reinterpret_cast<LPARAM>(done)) == FALSE) {
            delete done;
        }
    });
}

void DisarmAutoInject(GuiState& state) {
    if (state.autoInjectArmed && state.window != nullptr) {
        KillTimer(state.window, kAutoInjectTimer);
    }
    state.autoInjectArmed = false;
    state.autoInjectExe.clear();
    state.autoInjectPaths.clear();
    state.autoInjectSeen.clear();
}

void ArmAutoInject(GuiState& state, DWORD pid, const std::vector<std::wstring>& paths, const InjectOptions& options,
                   const ScrambleOptions& scramble) {
    DisarmAutoInject(state);
    if (!state.settings.autoInject || state.window == nullptr) {
        return;
    }
    std::wstring imagePath;
    if (!GetProcessImagePath(pid, imagePath)) {
        return;
    }
    state.autoInjectExe = BaseName(imagePath);
    state.autoInjectPaths = paths;
    state.autoInjectOptions = options;
    state.autoInjectScramble = scramble;
    std::vector<ProcessEntry> processes;
    if (EnumerateProcesses(processes)) {
        for (const ProcessEntry& process : processes) {
            if (EqualsNoCase(process.name, state.autoInjectExe)) {
                state.autoInjectSeen.push_back(process.pid);
            }
        }
    }
    if (std::find(state.autoInjectSeen.begin(), state.autoInjectSeen.end(), pid) == state.autoInjectSeen.end()) {
        state.autoInjectSeen.push_back(pid);
    }
    if (SetTimer(state.window, kAutoInjectTimer, 500, nullptr) != 0) {
        state.autoInjectArmed = true;
    }
}

void HandleAutoInjectTimer(GuiState& state) {
    if (!state.autoInjectArmed || state.injecting || !state.settings.autoInject) {
        return;
    }
    std::vector<ProcessEntry> processes;
    if (!EnumerateProcesses(processes)) {
        return;
    }
    for (const ProcessEntry& process : processes) {
        if (!EqualsNoCase(process.name, state.autoInjectExe)) {
            continue;
        }
        if (std::find(state.autoInjectSeen.begin(), state.autoInjectSeen.end(), process.pid) !=
            state.autoInjectSeen.end()) {
            continue;
        }
        state.autoInjectSeen.push_back(process.pid);
        StartInjection(state, process.pid, state.autoInjectPaths, state.autoInjectOptions, state.settings.injectDelayMs,
                       state.settings.delayBetweenMs, state.autoInjectScramble);
        break;
    }
}

void HandleInjectClick(GuiState& state) {
    const auto showError = [&state](const std::wstring& detail) {
        ShowResultDialog(state.window, state.dpi, false, L"Injection failed", detail);
    };

    const std::wstring typed = TrimSpaces(state.processText);
    ResolvedProcess target = ResolveCurrentSelection(state);
    if (target.pid == 0) {
        if (!typed.empty()) {
            showError(L"Process \"" + typed +
                      L"\" was not found. Enter the exact process name with .exe (for example RustClient.exe) "
                      L"or click Select to refresh the process list.");
        } else {
            showError(L"Select a target process first.");
        }
        return;
    }
    const DWORD pid = target.pid;
    const Arch arch = target.arch;
    if (pid != state.selectedPid || arch != state.selectedArch) {
        ApplySelection(state, pid, arch);
    }

    std::vector<std::wstring> paths;
    for (const DllItem& item : state.dlls) {
        if (item.enabled) {
            paths.push_back(item.path);
        }
    }
    if (paths.empty()) {
        showError(state.dlls.empty() ? L"Add at least one enabled DLL first."
                                     : L"Enable at least one DLL first.");
        return;
    }

    const InjectOptions options = BuildInjectOptions(state);
    const ScrambleOptions scramble = ActiveScramble(state.settings);
    StartInjection(state, pid, paths, options, state.settings.injectDelayMs, state.settings.delayBetweenMs, scramble);
    ArmAutoInject(state, pid, paths, options, scramble);
}

HWND CreateChild(GuiState& state, DWORD exStyle, const wchar_t* className, const wchar_t* text, DWORD style, int x,
                 int y, int width, int height, int id, HFONT font) {
    HWND hwnd = CreateWindowExW(exStyle, className, text, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | style, state.S(x),
                                state.S(y), state.S(width), state.S(height), state.window,
                                reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    if (hwnd != nullptr && font != nullptr) {
        SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    }
    return hwnd;
}

HBITMAP CreatePaintBitmap(int width, int height) {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    return CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
}

void CreateControls(GuiState& state) {
    const DWORD buttonStyle = BS_OWNERDRAW | WS_TABSTOP;
    const DWORD comboStyle = CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP;
    const DWORD processComboStyle = CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP;
    const DWORD listStyle =
        LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP;

    state.processCombo =
        CreateChild(state, 0, L"COMBOBOX", L"", processComboStyle, 76, 32, 376, 260, IDC_PROCESS, state.uiFont);
    state.refreshButton =
        CreateChild(state, 0, L"BUTTON", L"Select", buttonStyle, 460, 31, 76, 28, IDC_REFRESH, state.semiboldFont);

    state.dllList = CreateChild(state, 0, L"LISTBOX", L"", listStyle, 160, 136, 376, 140, IDC_DLL_LIST, state.uiFont);
    state.addButton =
        CreateChild(state, 0, L"BUTTON", L"Add DLL", buttonStyle, 24, 138, 124, 28, IDC_ADD, state.semiboldFont);
    state.toggleDllButton = CreateChild(state, 0, L"BUTTON", L"Enable / Disable", buttonStyle, 24, 173, 124, 28,
                                        IDC_TOGGLE_DLL, state.semiboldFont);
    state.removeButton =
        CreateChild(state, 0, L"BUTTON", L"Remove", buttonStyle, 24, 208, 124, 28, IDC_REMOVE, state.semiboldFont);
    state.clearButton =
        CreateChild(state, 0, L"BUTTON", L"Clear", buttonStyle, 24, 243, 124, 28, IDC_CLEAR, state.semiboldFont);

    state.methodCombo =
        CreateChild(state, 0, L"COMBOBOX", L"", comboStyle, 64, 303, 190, 220, IDC_METHOD, state.uiFont);
    state.eraseCheck = CreateChild(state, 0, L"BUTTON", L"Erase PE headers", buttonStyle, 262, 302, 140, 28, IDC_ERASE,
                                   state.uiFont);
    state.closeCheck = CreateChild(state, 0, L"BUTTON", L"Close after inject", buttonStyle, 408, 302, 138, 28,
                                   IDC_CLOSE_AFTER, state.uiFont);

    state.aboutButton =
        CreateChild(state, 0, L"BUTTON", L"About", buttonStyle, 14, 346, 100, 32, IDC_ABOUT, state.semiboldFont);
    state.helpButton =
        CreateChild(state, 0, L"BUTTON", L"Help", buttonStyle, 124, 346, 100, 32, IDC_HELP_BUTTON, state.semiboldFont);
    state.settingsButton = CreateChild(state, 0, L"BUTTON", L"Settings", buttonStyle, 234, 346, 112, 32, IDC_SETTINGS,
                                       state.semiboldFont);
    state.injectButton =
        CreateChild(state, 0, L"BUTTON", L"Inject", buttonStyle, 376, 346, 170, 32, IDC_INJECT, state.boldFont);

    if (state.processCombo != nullptr) {
        SendMessageW(state.processCombo, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), state.S(25));
        SendMessageW(state.processCombo, CB_SETITEMHEIGHT, 0, state.S(27));
    }
    if (state.methodCombo != nullptr) {
        for (const wchar_t* label : kMethodLabels) {
            SendMessageW(state.methodCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        }
        SendMessageW(state.methodCombo, CB_SETCURSEL, static_cast<WPARAM>(static_cast<int>(state.settings.method)), 0);
        SendMessageW(state.methodCombo, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), state.S(25));
        SendMessageW(state.methodCombo, CB_SETITEMHEIGHT, 0, state.S(27));
    }
    if (state.dllList != nullptr) {
        SendMessageW(state.dllList, LB_SETITEMHEIGHT, 0, state.S(30));
    }
    AttachListBackdrop(state);
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    GuiState* state = reinterpret_cast<GuiState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_CREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        state = static_cast<GuiState*>(create->lpCreateParams);
        state->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        DragAcceptFiles(window, TRUE);
        return 0;
    }
    if (state == nullptr) {
        return DefWindowProcW(window, message, wParam, lParam);
    }

    switch (message) {
        case WM_DROPFILES: {
            const HDROP drop = reinterpret_cast<HDROP>(wParam);
            if (!state->injecting) {
                const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
                for (UINT i = 0; i < count; ++i) {
                    const UINT length = DragQueryFileW(drop, i, nullptr, 0);
                    if (length == 0) {
                        continue;
                    }
                    std::wstring path(static_cast<size_t>(length) + 1, L'\0');
                    DragQueryFileW(drop, i, path.data(), length + 1);
                    path.resize(length);
                    AddDllFile(*state, path);
                }
            }
            DragFinish(drop);
            return 0;
        }
        case WM_DRAWITEM: {
            DrawOwnedControl(*state, reinterpret_cast<const DRAWITEMSTRUCT*>(lParam));
            return TRUE;
        }
        case WM_MEASUREITEM: {
            auto* measure = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
            if (measure != nullptr && measure->CtlType == ODT_COMBOBOX) {
                measure->itemHeight = static_cast<UINT>(state->S(28));
                measure->itemWidth = static_cast<UINT>(state->S(190));
                return TRUE;
            }
            if (measure != nullptr && measure->CtlType == ODT_LISTBOX) {
                measure->itemHeight = static_cast<UINT>(state->S(30));
                return TRUE;
            }
            break;
        }
        case WM_CTLCOLORLISTBOX: {
            HDC dc = reinterpret_cast<HDC>(wParam);
            const HWND control = reinterpret_cast<HWND>(lParam);
            if (control == state->dllList) {
                return reinterpret_cast<LRESULT>(GetStockObject(HOLLOW_BRUSH));
            }
            SetTextColor(dc, state->settings.textColor);
            SetBkColor(dc, RGB(250, 250, 251));
            return reinterpret_cast<LRESULT>(state->whiteBrush);
        }
        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);
            switch (id) {
                case IDC_REFRESH:
                    if (code == BN_CLICKED && !state->injecting) {
                        RefreshProcesses(*state);
                    }
                    break;
                case IDC_ADD:
                    if (code == BN_CLICKED && !state->injecting) {
                        BrowseAddDll(*state);
                    }
                    break;
                case IDC_TOGGLE_DLL:
                    if (code == BN_CLICKED && !state->injecting) {
                        ToggleSelectedDll(*state);
                    }
                    break;
                case IDC_REMOVE:
                    if (code == BN_CLICKED && !state->injecting) {
                        RemoveSelectedDll(*state);
                    }
                    break;
                case IDC_CLEAR:
                    if (code == BN_CLICKED && !state->injecting) {
                        ClearDlls(*state);
                    }
                    break;
                case IDC_PROCESS:
                    if (code == CBN_SELCHANGE) {
                        std::wstring label;
                        if (SelectedProcessLabel(*state, label)) {
                            state->processText = label;
                            state->processCaret = static_cast<int>(label.size());
                            state->processAllSelected = false;
                        }
                        if (state->processCombo != nullptr) {
                            InvalidateRect(state->processCombo, nullptr, FALSE);
                        }
                        UpdateSelectionInfo(*state);
                    } else if (code == CBN_SETFOCUS || code == CBN_KILLFOCUS) {
                        if (state->processCombo != nullptr) {
                            InvalidateRect(state->processCombo, nullptr, FALSE);
                        }
                    }
                    break;
                case IDC_METHOD:
                    if (code == CBN_SELCHANGE) {
                        const LRESULT method = SendMessageW(state->methodCombo, CB_GETCURSEL, 0, 0);
                        if (method >= 0 && method <= static_cast<LRESULT>(Method::ManualMap)) {
                            state->settings.method = static_cast<Method>(method);
                        }
                        UpdateControlStates(*state);
                    }
                    break;
                case IDC_ERASE:
                    if (code == BN_CLICKED && !state->injecting && IsWindowEnabled(state->eraseCheck) != FALSE) {
                        state->settings.erasePe = !state->settings.erasePe;
                        UpdateControlStates(*state);
                    }
                    break;
                case IDC_CLOSE_AFTER:
                    if (code == BN_CLICKED && !state->injecting) {
                        state->settings.closeOnInject = !state->settings.closeOnInject;
                        UpdateControlStates(*state);
                    }
                    break;
                case IDC_SETTINGS:
                    if (code == BN_CLICKED && !state->injecting) {
                        const COLORREF oldBg1 = state->settings.backgroundColor1;
                        const COLORREF oldBg2 = state->settings.backgroundColor2;
                        if (ShowSettingsDialog(state->window, state->dpi, state->settings, state->selectedPid,
                                               state->selectedArch, state->secureMode)) {
                            SyncControlsFromSettings(*state);
                            if (state->settings.backgroundColor1 != oldBg1 ||
                                state->settings.backgroundColor2 != oldBg2) {
                                RebuildBackground(*state);
                            }
                            if (state->settings.autoInject) {
                                if (state->autoInjectArmed) {
                                    state->autoInjectOptions = BuildInjectOptions(*state);
                                    state->autoInjectScramble = ActiveScramble(state->settings);
                                }
                            } else {
                                DisarmAutoInject(*state);
                            }
                            RedrawWindow(window, nullptr, nullptr,
                                         RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE | RDW_UPDATENOW);
                        }
                    }
                    break;
                case IDC_INJECT:
                    if (code == BN_CLICKED && !state->injecting) {
                        HandleInjectClick(*state);
                    }
                    break;
                case IDC_ABOUT:
                    if (code == BN_CLICKED) {
                        ShowAbout(*state);
                    }
                    break;
                case IDC_HELP_BUTTON:
                    if (code == BN_CLICKED) {
                        ShowHelp(*state);
                    }
                    break;
                default:
                    break;
            }
            return 0;
        }
        case kMsgDone: {
            const std::unique_ptr<DoneInfo> done(reinterpret_cast<DoneInfo*>(lParam));
            if (state->worker.joinable()) {
                state->worker.join();
            }
            state->injecting = false;
            UpdateControlStates(*state);
            if (done) {
                if (done->allOk && state->closeChecked) {
                    PostMessageW(window, WM_CLOSE, 0, 0);
                    return 0;
                }
                if (done->allOk) {
                    const std::wstring dllWord = done->total == 1 ? L"DLL" : L"DLLs";
                    const std::wstring detail = std::to_wstring(done->total) + L" " + dllWord + L" injected into " +
                                                done->targetName + L" (PID " + std::to_wstring(done->pid) + L").";
                    ShowResultDialog(state->window, state->dpi, true, L"Injection has been successfully completed.",
                                     detail);
                } else {
                    std::wstring detail;
                    if (done->succeeded > 0) {
                        detail = std::to_wstring(done->succeeded) + L" of " + std::to_wstring(done->total) +
                                 L" DLLs were injected.\n";
                    }
                    detail += done->failureDetail.empty() ? L"One or more DLLs failed to inject."
                                                          : done->failureDetail;
                    ShowResultDialog(state->window, state->dpi, false, L"Injection failed", detail);
                }
            }
            return 0;
        }
        case WM_TIMER:
            if (wParam == kAutoInjectTimer) {
                HandleAutoInjectTimer(*state);
                return 0;
            }
            break;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(window, &ps);
            if (state->paintDc != nullptr) {
                PaintMainWindow(*state, state->paintDc);
                const int width = ps.rcPaint.right - ps.rcPaint.left;
                const int height = ps.rcPaint.bottom - ps.rcPaint.top;
                if (width > 0 && height > 0) {
                    BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, width, height, state->paintDc, ps.rcPaint.left,
                           ps.rcPaint.top, SRCCOPY);
                }
            } else {
                PaintMainWindow(*state, dc);
            }
            EndPaint(window, &ps);
            return 0;
        }
        case WM_CLOSE:
            if (state->injecting) {
                return 0;
            }
            DestroyWindow(window);
            return 0;
        case WM_DESTROY:
            DisarmAutoInject(*state);
            if (state->worker.joinable()) {
                state->worker.join();
            }
            PostQuitMessage(0);
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            break;
        default:
            break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

}

void ProcessFieldEdited(GuiState& state) {
    UpdateSelectionInfo(state);
}

void ReplaceDllAt(GuiState& state, int index) {
    if (state.injecting || index < 0 || static_cast<size_t>(index) >= state.dlls.size()) {
        return;
    }
    const std::wstring initialPath = state.dlls[static_cast<size_t>(index)].path;
    std::wstring chosen;
    if (!PickDllFile(state, initialPath, L"Replace DLL", chosen)) {
        return;
    }
    const std::wstring path = FullPathOf(chosen);
    const std::wstring name = BaseName(path);
    if (!HasDllExtension(name)) {
        return;
    }
    for (size_t i = 0; i < state.dlls.size(); ++i) {
        if (i != static_cast<size_t>(index) && EqualsNoCase(state.dlls[i].path, path)) {
            return;
        }
    }
    DllItem& item = state.dlls[static_cast<size_t>(index)];
    item.path = path;
    item.name = name;
    item.enabled = true;
    SendMessageW(state.dllList, LB_DELETESTRING, static_cast<WPARAM>(index), 0);
    SendMessageW(state.dllList, LB_INSERTSTRING, static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(name.c_str()));
    SendMessageW(state.dllList, LB_SETCURSEL, static_cast<WPARAM>(index), 0);
    InvalidateRect(state.dllList, nullptr, TRUE);
}

int RunGui(HINSTANCE instance, int showCmd) {
    Gdiplus::GdiplusStartupInput gdiplusInput;
    ULONG_PTR gdiplusToken = 0;
    const bool gdiplusReady = Gdiplus::GdiplusStartup(&gdiplusToken, &gdiplusInput, nullptr) == Gdiplus::Ok;

    GuiState state;
    {
        int argc = 0;
        wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv != nullptr) {
            for (int i = 1; i < argc; ++i) {
                if (_wcsicmp(argv[i], L"--secure") == 0) {
                    state.secureMode = true;
                }
            }
            LocalFree(argv);
        }
        if (state.secureMode) {
            state.settings.stealthInject = true;
            state.settings.method = Method::ManualMap;
            state.settings.erasePe = true;
            state.settings.scramblePreset = ScramblePreset::None;
            state.settings.scramble = ScrambleOptions{};
        }
    }
    {
        HDC screen = GetDC(nullptr);
        if (screen != nullptr) {
            const int dpi = GetDeviceCaps(screen, LOGPIXELSX);
            if (dpi > 0) {
                state.dpi = static_cast<UINT>(dpi);
            }
            ReleaseDC(nullptr, screen);
        }
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance;
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kWindowClass;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        if (gdiplusReady) {
            Gdiplus::GdiplusShutdown(gdiplusToken);
        }
        return 1;
    }

    const DWORD windowStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    const DWORD windowExStyle = WS_EX_ACCEPTFILES | WS_EX_CONTROLPARENT;
    const int clientWidth = state.S(kClientWidth);
    const int clientHeight = state.S(kClientHeight);
    RECT windowRect{0, 0, clientWidth, clientHeight};
    AdjustWindowRectEx(&windowRect, windowStyle, FALSE, windowExStyle);
    HWND window = CreateWindowExW(windowExStyle, kWindowClass,
                                  state.secureMode ? L"Ghost 1.0 - Secure Mode" : kWindowTitle, windowStyle,
                                  CW_USEDEFAULT, CW_USEDEFAULT, windowRect.right - windowRect.left,
                                  windowRect.bottom - windowRect.top, nullptr, nullptr, instance, &state);
    if (window == nullptr) {
        if (gdiplusReady) {
            Gdiplus::GdiplusShutdown(gdiplusToken);
        }
        return 1;
    }
    state.window = window;

    LoadIconWithScaleDown(instance, MAKEINTRESOURCEW(1), state.S(44), state.S(44), &state.headerIcon);
    LoadIconWithScaleDown(instance, MAKEINTRESOURCEW(1), GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
                          &state.bigIcon);
    LoadIconWithScaleDown(instance, MAKEINTRESOURCEW(1), GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                          &state.smallIcon);
    if (state.bigIcon != nullptr) {
        SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(state.bigIcon));
    }
    if (state.smallIcon != nullptr) {
        SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(state.smallIcon));
    }

    state.whiteBrush = CreateSolidBrush(RGB(250, 250, 251));

    state.backgroundBitmap =
        LoadEmbeddedBackground(clientWidth, clientHeight, state.settings.backgroundColor1, state.settings.backgroundColor2);
    if (state.backgroundBitmap != nullptr) {
        state.backgroundDc = CreateCompatibleDC(nullptr);
        if (state.backgroundDc != nullptr) {
            SelectObject(state.backgroundDc, state.backgroundBitmap);
        } else {
            DeleteObject(state.backgroundBitmap);
            state.backgroundBitmap = nullptr;
        }
    }
    if (state.backgroundDc == nullptr) {
        HDC screen = GetDC(window);
        state.backgroundBitmap = CreateCompatibleBitmap(screen, clientWidth, clientHeight);
        ReleaseDC(window, screen);
        state.backgroundDc = CreateCompatibleDC(nullptr);
        if (state.backgroundDc != nullptr && state.backgroundBitmap != nullptr) {
            SelectObject(state.backgroundDc, state.backgroundBitmap);
            RECT all{0, 0, clientWidth, clientHeight};
            FillRect(state.backgroundDc, &all, state.whiteBrush);
        }
    }

    state.paintBitmap = CreatePaintBitmap(clientWidth, clientHeight);
    state.paintDc = CreateCompatibleDC(nullptr);
    if (state.paintDc != nullptr && state.paintBitmap != nullptr) {
        SelectObject(state.paintDc, state.paintBitmap);
    } else {
        if (state.paintDc != nullptr) {
            DeleteDC(state.paintDc);
            state.paintDc = nullptr;
        }
        if (state.paintBitmap != nullptr) {
            DeleteObject(state.paintBitmap);
            state.paintBitmap = nullptr;
        }
    }

    state.uiFont = CreateUiFont(state.dpi, 9, FW_NORMAL, false, L"Segoe UI");
    state.semiboldFont = CreateUiFont(state.dpi, 9, FW_SEMIBOLD, false, L"Segoe UI");
    state.italicFont = CreateUiFont(state.dpi, 9, FW_NORMAL, true, L"Segoe UI");
    state.boldFont = CreateUiFont(state.dpi, 11, FW_BOLD, false, L"Segoe UI");

    CreateControls(state);

    RefreshProcesses(state);
    UpdateControlStates(state);

    ShowWindow(window, showCmd);
    UpdateWindow(window);
    if (state.processCombo != nullptr) {
        SetFocus(state.processCombo);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(window, &msg) == FALSE) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    const int exitCode = static_cast<int>(msg.wParam);

    if (state.worker.joinable()) {
        state.worker.join();
    }
    if (state.backgroundDc != nullptr) {
        DeleteDC(state.backgroundDc);
    }
    if (state.backgroundBitmap != nullptr) {
        DeleteObject(state.backgroundBitmap);
    }
    if (state.paintDc != nullptr) {
        DeleteDC(state.paintDc);
    }
    if (state.paintBitmap != nullptr) {
        DeleteObject(state.paintBitmap);
    }
    if (state.whiteBrush != nullptr) {
        DeleteObject(state.whiteBrush);
    }
    for (HFONT font : {state.uiFont, state.semiboldFont, state.italicFont, state.boldFont}) {
        if (font != nullptr) {
            DeleteObject(font);
        }
    }
    for (HICON icon : {state.processIcon, state.headerIcon, state.bigIcon, state.smallIcon}) {
        if (icon != nullptr) {
            DestroyIcon(icon);
        }
    }
    if (gdiplusReady) {
        Gdiplus::GdiplusShutdown(gdiplusToken);
    }
    return exitCode;
}
