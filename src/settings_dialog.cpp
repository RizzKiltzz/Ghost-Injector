#include "settings_dialog.h"

#include "result_dialog.h"
#include "scrambler.h"
#include "target_process.h"

#include <algorithm>
#include <commctrl.h>
#include <commdlg.h>
#include <cwctype>
#include <objidl.h>
#include <shellapi.h>

namespace Gdiplus {
using std::max;
using std::min;
}
#include <gdiplus.h>

namespace {

const wchar_t kSettingsClass[] = L"GhostSettingsWindow";
const wchar_t kAdvancedSettingsClass[] = L"GhostAdvancedSettingsWindow";
const wchar_t kAdvancedScrambleClass[] = L"GhostScrambleSettingsWindow";
const wchar_t kProcessInfoClass[] = L"GhostProcessInfoWindow";

const COLORREF kWindowRgb = RGB(26, 28, 34);
const COLORREF kPanelRgb = RGB(33, 36, 44);
const COLORREF kFieldRgb = RGB(43, 46, 57);
const COLORREF kTextRgb = RGB(232, 235, 242);
const COLORREF kDimRgb = RGB(148, 153, 168);
const COLORREF kGroupTitleRgb = RGB(255, 172, 152);

const wchar_t* const kMethodNames[] = {
    L"CreateRemoteThread",
    L"NtCreateThreadEx",
    L"QueueUserAPC",
    L"Thread Hijack",
    L"Manual Map",
};

const wchar_t* const kScrambleNames[] = {
    L"None",
    L"Basic",
    L"Standard",
    L"Extreme",
    L"Custom",
};

struct Skin {
    UINT dpi = 96;
    HFONT font = nullptr;
    HFONT semibold = nullptr;
    HFONT title = nullptr;
    HFONT smallFont = nullptr;
    HBRUSH fieldBrush = nullptr;
    HBRUSH panelBrush = nullptr;

    int S(int value) const {
        return MulDiv(value, static_cast<int>(dpi), 96);
    }
    float F(float value) const {
        return value * static_cast<float>(dpi) / 96.0f;
    }
};

HFONT MakeFont(UINT dpi, int pointSize, int weight) {
    LOGFONTW lf{};
    lf.lfHeight = -MulDiv(pointSize, static_cast<int>(dpi), 72);
    lf.lfWeight = weight;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    wcsncpy_s(lf.lfFaceName, L"Segoe UI", _TRUNCATE);
    return CreateFontIndirectW(&lf);
}

bool InitSkin(Skin& skin, UINT dpi) {
    skin.dpi = dpi == 0 ? 96 : dpi;
    skin.font = MakeFont(skin.dpi, 9, FW_NORMAL);
    skin.semibold = MakeFont(skin.dpi, 9, FW_SEMIBOLD);
    skin.title = MakeFont(skin.dpi, 13, FW_SEMIBOLD);
    skin.smallFont = MakeFont(skin.dpi, 8, FW_NORMAL);
    skin.fieldBrush = CreateSolidBrush(kFieldRgb);
    skin.panelBrush = CreateSolidBrush(kPanelRgb);
    return skin.font != nullptr && skin.semibold != nullptr && skin.title != nullptr && skin.smallFont != nullptr &&
           skin.fieldBrush != nullptr && skin.panelBrush != nullptr;
}

void FreeSkin(Skin& skin) {
    for (HFONT* font : {&skin.font, &skin.semibold, &skin.title, &skin.smallFont}) {
        if (*font != nullptr) {
            DeleteObject(*font);
            *font = nullptr;
        }
    }
    for (HBRUSH* brush : {&skin.fieldBrush, &skin.panelBrush}) {
        if (*brush != nullptr) {
            DeleteObject(*brush);
            *brush = nullptr;
        }
    }
}

void AddRoundRect(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float radius) {
    if (w <= 0.0f || h <= 0.0f) {
        return;
    }
    float r = radius;
    if (r > w * 0.5f) r = w * 0.5f;
    if (r > h * 0.5f) r = h * 0.5f;
    if (r <= 0.5f) {
        path.AddRectangle(Gdiplus::RectF(x, y, w, h));
        return;
    }
    const float d = r * 2.0f;
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

void FillRoundRect(Gdiplus::Graphics& g, float x, float y, float w, float h, float radius, const Gdiplus::Color& fill,
                   const Gdiplus::Color* border, float borderWidth) {
    Gdiplus::GraphicsPath outer;
    AddRoundRect(outer, x, y, w, h, radius);
    Gdiplus::SolidBrush brush(fill);
    g.FillPath(&brush, &outer);
    if (border != nullptr && borderWidth > 0.0f) {
        const float inset = borderWidth * 0.5f;
        Gdiplus::GraphicsPath inner;
        AddRoundRect(inner, x + inset, y + inset, w - borderWidth, h - borderWidth, std::max(0.0f, radius - inset));
        Gdiplus::Pen pen(*border, borderWidth);
        g.DrawPath(&pen, &inner);
    }
}

void DrawTextLine(HDC dc, const std::wstring& text, RECT rc, HFONT font, COLORREF color, UINT flags) {
    if (font != nullptr) {
        SelectObject(dc, font);
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rc, flags);
}

bool EnsureWindowClass(const wchar_t* name, WNDPROC proc) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DROPSHADOW | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = name;
    if (RegisterClassExW(&wc) != 0) {
        return true;
    }
    return GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

void CenterOver(HWND owner, int width, int height, int& x, int& y) {
    RECT rc{};
    if (owner != nullptr && GetWindowRect(owner, &rc) != FALSE) {
        x = rc.left + ((rc.right - rc.left) - width) / 2;
        y = rc.top + ((rc.bottom - rc.top) - height) / 2;
    } else {
        x = (GetSystemMetrics(SM_CXSCREEN) - width) / 2;
        y = (GetSystemMetrics(SM_CYSCREEN) - height) / 2;
    }
}

void ApplyRoundedRegion(const Skin& skin, HWND hwnd, int width, int height) {
    const int radius = skin.S(12);
    HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, radius * 2, radius * 2);
    if (region != nullptr) {
        SetWindowRgn(hwnd, region, TRUE);
    }
}

HWND MakeChild(const Skin& skin, HWND parent, const wchar_t* className, const wchar_t* text, DWORD style, int x, int y,
               int width, int height, int id, HFONT font) {
    HWND hwnd = CreateWindowExW(0, className, text, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | style, skin.S(x), skin.S(y),
                                skin.S(width), skin.S(height), parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                GetModuleHandleW(nullptr), nullptr);
    if (hwnd != nullptr && font != nullptr) {
        SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    }
    return hwnd;
}

HWND MakeButton(const Skin& skin, HWND parent, const wchar_t* text, int x, int y, int width, int height, int id,
                HFONT font) {
    return MakeChild(skin, parent, L"BUTTON", text, BS_OWNERDRAW | WS_TABSTOP, x, y, width, height, id, font);
}

void RunModal(HWND dialog, HWND owner) {
    if (owner != nullptr) {
        EnableWindow(owner, FALSE);
    }
    ShowWindow(dialog, SW_SHOW);
    UpdateWindow(dialog);
    SetForegroundWindow(dialog);
    SetFocus(dialog);
    MSG msg{};
    while (IsWindow(dialog) != FALSE && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && (msg.hwnd == dialog || IsChild(dialog, msg.hwnd) != FALSE)) {
            wchar_t cls[64] = {};
            if (GetClassNameW(msg.hwnd, cls, 64) == 0) {
                cls[0] = L'\0';
            }
            const bool isEdit = _wcsicmp(cls, L"Edit") == 0;
            const bool isCombo = _wcsicmp(cls, L"ComboBox") == 0;
            const bool comboOpen = isCombo && SendMessageW(msg.hwnd, CB_GETDROPPEDSTATE, 0, 0) != 0;
            if (msg.wParam == VK_ESCAPE && !comboOpen) {
                PostMessageW(dialog, WM_CLOSE, 0, 0);
                continue;
            }
            if (msg.wParam == VK_RETURN && (msg.hwnd == dialog || isEdit || (isCombo && !comboOpen))) {
                PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), 0);
                continue;
            }
        }
        if (IsDialogMessageW(dialog, &msg) == FALSE) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (IsWindow(dialog) != FALSE) {
        DestroyWindow(dialog);
    }
    if (owner != nullptr) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
}

std::wstring HexColor(COLORREF color) {
    return Format(L"#%02X%02X%02X", static_cast<unsigned>(GetRValue(color)), static_cast<unsigned>(GetGValue(color)),
                  static_cast<unsigned>(GetBValue(color)));
}

bool PickColor(HWND owner, COLORREF& color) {
    static COLORREF custom[16] = {};
    CHOOSECOLORW cc{};
    cc.lStructSize = sizeof(cc);
    cc.hwndOwner = owner;
    cc.rgbResult = color;
    cc.lpCustColors = custom;
    cc.Flags = CC_FULLOPEN | CC_RGBINIT | CC_ANYCOLOR;
    if (ChooseColorW(&cc) == FALSE) {
        return false;
    }
    color = cc.rgbResult;
    return true;
}

void PaintDarkComboClosed(const Skin& skin, HWND hwnd, HDC dc) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) {
        return;
    }
    SetBkColor(dc, kPanelRgb);
    ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &rc, nullptr, 0, nullptr);

    const bool disabled = IsWindowEnabled(hwnd) == FALSE;
    const bool focused = GetFocus() == hwnd;
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        const float pad = skin.F(1.0f);
        const float x = static_cast<float>(rc.left) + pad;
        const float y = static_cast<float>(rc.top) + pad;
        const float w = static_cast<float>(rc.right - rc.left) - pad * 2.0f;
        const float h = static_cast<float>(rc.bottom - rc.top) - pad * 2.0f;
        const Gdiplus::Color fill = disabled ? Gdiplus::Color(255, 36, 39, 48) : Gdiplus::Color(255, 43, 46, 57);
        const Gdiplus::Color border = focused ? Gdiplus::Color(235, 96, 150, 240)
                                              : Gdiplus::Color(disabled ? 60 : 95, 255, 255, 255);
        FillRoundRect(g, x, y, w, h, skin.F(6.0f), fill, &border, skin.F(focused ? 1.5f : 1.0f));

        const float cx = static_cast<float>(rc.right) - skin.F(16.0f);
        const float cy = (static_cast<float>(rc.top) + static_cast<float>(rc.bottom)) * 0.5f;
        const Gdiplus::Pen pen(Gdiplus::Color(disabled ? 110 : 230, disabled ? 96 : 200, disabled ? 100 : 204,
                                              disabled ? 112 : 216),
                               skin.F(1.6f));
        const Gdiplus::PointF points[3] = {
            Gdiplus::PointF(cx - skin.F(4.0f), cy - skin.F(2.0f)),
            Gdiplus::PointF(cx, cy + skin.F(2.3f)),
            Gdiplus::PointF(cx + skin.F(4.0f), cy - skin.F(2.0f)),
        };
        g.DrawLines(&pen, points, 3);
    }
    wchar_t text[256] = {};
    GetWindowTextW(hwnd, text, 256);
    RECT tr{rc.left + skin.S(11), rc.top, rc.right - skin.S(28), rc.bottom};
    DrawTextLine(dc, text, tr, skin.font, disabled ? kDimRgb : kTextRgb,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

void DrawDarkComboItem(const Skin& skin, const DRAWITEMSTRUCT* item) {
    if (item->itemID == static_cast<UINT>(-1)) {
        PaintDarkComboClosed(skin, item->hwndItem, item->hDC);
        return;
    }
    HDC dc = item->hDC;
    const RECT rc = item->rcItem;
    const bool selected = (item->itemState & ODS_SELECTED) != 0;
    const bool disabled = IsWindowEnabled(item->hwndItem) == FALSE || (item->itemState & ODS_DISABLED) != 0;
    SetBkColor(dc, selected ? RGB(62, 66, 80) : RGB(32, 35, 43));
    ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &rc, nullptr, 0, nullptr);
    wchar_t text[512] = {};
    SendMessageW(item->hwndItem, CB_GETLBTEXT, static_cast<WPARAM>(item->itemID), reinterpret_cast<LPARAM>(text));
    RECT tr = rc;
    tr.left += skin.S(11);
    tr.right -= skin.S(8);
    DrawTextLine(dc, text, tr, skin.font, disabled ? kDimRgb : kTextRgb,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

LRESULT CALLBACK DarkComboSubclassProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR idSubclass,
                                       DWORD_PTR refData) {
    const Skin* skin = reinterpret_cast<const Skin*>(refData);
    switch (message) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            if (skin != nullptr) {
                PaintDarkComboClosed(*skin, hwnd, dc);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_PRINTCLIENT:
            if (skin != nullptr) {
                PaintDarkComboClosed(*skin, hwnd, reinterpret_cast<HDC>(wParam));
            }
            return 0;
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, DarkComboSubclassProc, idSubclass);
            break;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_ENABLE:
        case CB_SETCURSEL:
        case CB_RESETCONTENT:
        case CB_SHOWDROPDOWN: {
            const LRESULT result = DefSubclassProc(hwnd, message, wParam, lParam);
            InvalidateRect(hwnd, nullptr, FALSE);
            UpdateWindow(hwnd);
            return result;
        }
        default:
            break;
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

HWND MakeCombo(const Skin& skin, HWND parent, int x, int y, int w, int h, int id, const wchar_t* const* items, int count,
               HFONT font) {
    const DWORD style = CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP;
    HWND combo = MakeChild(skin, parent, L"COMBOBOX", L"", style, x, y, w, h, id, font);
    if (combo == nullptr) {
        return nullptr;
    }
    for (int i = 0; i < count; ++i) {
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(items[i]));
    }
    SendMessageW(combo, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), skin.S(24));
    SendMessageW(combo, CB_SETITEMHEIGHT, 0, skin.S(26));
    SetWindowSubclass(combo, DarkComboSubclassProc, 1, reinterpret_cast<DWORD_PTR>(&skin));
    return combo;
}

enum class ButtonKind { Normal, Primary, Toggle, Close, Swatch, SpinUp, SpinDown, Tab };

struct ButtonPaint {
    ButtonKind kind = ButtonKind::Normal;
    bool toggled = false;
    bool locked = false;
    bool active = false;
    COLORREF swatch = 0;
};

ButtonPaint NormalSpec() {
    return ButtonPaint{};
}
ButtonPaint PrimarySpec() {
    ButtonPaint spec;
    spec.kind = ButtonKind::Primary;
    return spec;
}
ButtonPaint CloseSpec() {
    ButtonPaint spec;
    spec.kind = ButtonKind::Close;
    return spec;
}
ButtonPaint ToggleSpec(bool toggled, bool locked = false) {
    ButtonPaint spec;
    spec.kind = ButtonKind::Toggle;
    spec.toggled = toggled;
    spec.locked = locked;
    return spec;
}
ButtonPaint SwatchSpec(COLORREF color) {
    ButtonPaint spec;
    spec.kind = ButtonKind::Swatch;
    spec.swatch = color;
    return spec;
}
ButtonPaint SpinSpec(bool up) {
    ButtonPaint spec;
    spec.kind = up ? ButtonKind::SpinUp : ButtonKind::SpinDown;
    return spec;
}
ButtonPaint TabSpec(bool active) {
    ButtonPaint spec;
    spec.kind = ButtonKind::Tab;
    spec.active = active;
    return spec;
}

void PaintDialogButton(const Skin& skin, const DRAWITEMSTRUCT* item, const ButtonPaint& bp) {
    HDC dc = item->hDC;
    const RECT rc = item->rcItem;
    SetBkColor(dc, kWindowRgb);
    ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &rc, nullptr, 0, nullptr);

    const bool disabled = (item->itemState & ODS_DISABLED) != 0;
    const bool pressed = (item->itemState & ODS_SELECTED) != 0;
    const bool focused = (item->itemState & ODS_FOCUS) != 0 && !disabled;
    const float pad = skin.F(1.0f);
    const float x = static_cast<float>(rc.left) + pad;
    const float y = static_cast<float>(rc.top) + pad;
    const float w = static_cast<float>(rc.right - rc.left) - pad * 2.0f;
    const float h = static_cast<float>(rc.bottom - rc.top) - pad * 2.0f;
    const float midY = static_cast<float>(rc.top + rc.bottom) * 0.5f;
    const float midX = static_cast<float>(rc.left + rc.right) * 0.5f;

    wchar_t textBuf[256] = {};
    GetWindowTextW(item->hwndItem, textBuf, 256);
    const std::wstring label = textBuf;

    HFONT font = skin.semibold;
    COLORREF textColor = kTextRgb;
    RECT textRect = rc;
    UINT textFlags = DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS;

    switch (bp.kind) {
        case ButtonKind::Normal: {
            const Gdiplus::Color fill = disabled ? Gdiplus::Color(130, 44, 47, 56)
                                                 : (pressed ? Gdiplus::Color(240, 64, 68, 82)
                                                            : Gdiplus::Color(215, 47, 50, 61));
            const Gdiplus::Color border = focused ? Gdiplus::Color(230, 96, 150, 240)
                                                  : Gdiplus::Color(92, 255, 255, 255);
            {
                Gdiplus::Graphics g(dc);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
                FillRoundRect(g, x, y, w, h, skin.F(6.0f), fill, &border, skin.F(focused ? 1.4f : 1.0f));
            }
            textColor = disabled ? kDimRgb : kTextRgb;
            textRect = RECT{rc.left + skin.S(6), rc.top, rc.right - skin.S(6), rc.bottom};
            break;
        }
        case ButtonKind::Primary: {
            const Gdiplus::Color fill = disabled ? Gdiplus::Color(120, 120, 116, 120)
                                                 : (pressed ? Gdiplus::Color(255, 194, 68, 48)
                                                            : Gdiplus::Color(255, 226, 86, 62));
            const Gdiplus::Color border = focused ? Gdiplus::Color(235, 255, 255, 255)
                                                  : Gdiplus::Color(70, 255, 255, 255);
            {
                Gdiplus::Graphics g(dc);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
                FillRoundRect(g, x, y, w, h, skin.F(7.0f), fill, &border, skin.F(focused ? 1.5f : 1.0f));
            }
            textColor = disabled ? RGB(215, 218, 224) : RGB(255, 255, 255);
            textRect = RECT{rc.left + skin.S(6), rc.top, rc.right - skin.S(6), rc.bottom};
            break;
        }
        case ButtonKind::Toggle: {
            const bool locked = bp.locked || disabled;
            const float trackW = skin.F(30.0f);
            const float trackH = skin.F(16.0f);
            const float tx = static_cast<float>(rc.left) + skin.F(1.0f);
            const float ty = midY - trackH * 0.5f;
            const float knob = skin.F(12.0f);
            {
                Gdiplus::Graphics g(dc);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
                if (bp.toggled) {
                    const Gdiplus::Color fill = locked ? Gdiplus::Color(170, 170, 82, 70)
                                                       : (pressed ? Gdiplus::Color(255, 236, 104, 80)
                                                                  : Gdiplus::Color(255, 226, 86, 62));
                    if (focused) {
                        const Gdiplus::Color border(220, 255, 210, 200);
                        FillRoundRect(g, tx, ty, trackW, trackH, trackH * 0.5f, fill, &border, skin.F(1.2f));
                    } else {
                        FillRoundRect(g, tx, ty, trackW, trackH, trackH * 0.5f, fill, nullptr, 0.0f);
                    }
                } else {
                    const Gdiplus::Color fill = locked ? Gdiplus::Color(36, 255, 255, 255)
                                                       : Gdiplus::Color(64, 255, 255, 255);
                    const Gdiplus::Color border = focused ? Gdiplus::Color(230, 96, 150, 240)
                                                          : Gdiplus::Color(locked ? 90 : 170, 125, 131, 146);
                    FillRoundRect(g, tx, ty, trackW, trackH, trackH * 0.5f, fill, &border,
                                  skin.F(focused ? 1.4f : 1.0f));
                }
                const float kx = bp.toggled ? tx + trackW - knob - skin.F(2.0f) : tx + skin.F(2.0f);
                const float ky = midY - knob * 0.5f;
                const Gdiplus::Color knobFill =
                    bp.toggled ? (locked ? Gdiplus::Color(220, 220, 222, 228) : Gdiplus::Color(255, 255, 255, 255))
                               : (locked ? Gdiplus::Color(200, 120, 124, 134) : Gdiplus::Color(230, 200, 203, 214));
                Gdiplus::SolidBrush knobBrush(knobFill);
                g.FillEllipse(&knobBrush, kx, ky, knob, knob);
            }
            textRect = RECT{rc.left + skin.S(38), rc.top, rc.right - skin.S(2), rc.bottom};
            textColor = locked ? kDimRgb : kTextRgb;
            font = skin.font;
            textFlags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS;
            break;
        }
        case ButtonKind::Close: {
            {
                Gdiplus::Graphics g(dc);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
                if (pressed) {
                    const Gdiplus::Color fill(60, 255, 255, 255);
                    FillRoundRect(g, x, y, w, h, skin.F(6.0f), fill, nullptr, 0.0f);
                }
                const Gdiplus::Color lineColor = focused ? Gdiplus::Color(255, 255, 255, 255)
                                                         : Gdiplus::Color(200, 225, 229, 238);
                const float arm = skin.F(4.6f);
                Gdiplus::Pen pen(lineColor, skin.F(1.6f));
                pen.SetStartCap(Gdiplus::LineCapRound);
                pen.SetEndCap(Gdiplus::LineCapRound);
                g.DrawLine(&pen, midX - arm, midY - arm, midX + arm, midY + arm);
                g.DrawLine(&pen, midX + arm, midY - arm, midX - arm, midY + arm);
            }
            return;
        }
        case ButtonKind::Swatch: {
            {
                Gdiplus::Graphics g(dc);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
                const Gdiplus::Color fill(255, 43, 46, 57);
                const Gdiplus::Color border = focused ? Gdiplus::Color(235, 96, 150, 240)
                                                      : Gdiplus::Color(90, 255, 255, 255);
                FillRoundRect(g, x, y, w, h, skin.F(6.0f), fill, &border, skin.F(focused ? 1.4f : 1.0f));
                const Gdiplus::Color chip(255, GetRValue(bp.swatch), GetGValue(bp.swatch), GetBValue(bp.swatch));
                const Gdiplus::Color chipBorder(110, 255, 255, 255);
                FillRoundRect(g, x + skin.F(4.0f), y + skin.F(4.0f), skin.F(38.0f), h - skin.F(8.0f), skin.F(4.0f),
                              chip, &chipBorder, skin.F(1.0f));
            }
            textRect = RECT{rc.left + skin.S(50), rc.top, rc.right - skin.S(8), rc.bottom};
            textColor = kTextRgb;
            font = skin.font;
            textFlags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS;
            break;
        }
        case ButtonKind::SpinUp:
        case ButtonKind::SpinDown: {
            {
                Gdiplus::Graphics g(dc);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
                const Gdiplus::Color fill = pressed ? Gdiplus::Color(255, 68, 72, 86)
                                                    : Gdiplus::Color(255, 50, 54, 66);
                const Gdiplus::Color border(80, 255, 255, 255);
                FillRoundRect(g, x, y, w, h, skin.F(4.0f), fill, &border, skin.F(1.0f));
                const float dx = skin.F(3.0f);
                const float dy = skin.F(1.6f);
                const float dir = bp.kind == ButtonKind::SpinUp ? 1.0f : -1.0f;
                Gdiplus::Pen pen(Gdiplus::Color(220, 200, 204, 216), std::max(1.0f, skin.F(1.4f)));
                pen.SetStartCap(Gdiplus::LineCapRound);
                pen.SetEndCap(Gdiplus::LineCapRound);
                const Gdiplus::PointF points[3] = {
                    Gdiplus::PointF(midX - dx, midY + dy * dir),
                    Gdiplus::PointF(midX, midY - dy * dir),
                    Gdiplus::PointF(midX + dx, midY + dy * dir),
                };
                g.DrawLines(&pen, points, 3);
            }
            return;
        }
        case ButtonKind::Tab: {
            if (bp.active) {
                Gdiplus::Graphics g(dc);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
                const Gdiplus::Color fill(255, 226, 86, 62);
                FillRoundRect(g, x, y, w, h, skin.F(7.0f), fill, nullptr, 0.0f);
                textColor = RGB(255, 255, 255);
                font = skin.semibold;
            } else {
                Gdiplus::Graphics g(dc);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
                const Gdiplus::Color fill = pressed ? Gdiplus::Color(255, 70, 74, 88)
                                                    : Gdiplus::Color(255, 50, 53, 65);
                const Gdiplus::Color border = focused ? Gdiplus::Color(230, 96, 150, 240)
                                                      : Gdiplus::Color(80, 255, 255, 255);
                FillRoundRect(g, x, y, w, h, skin.F(7.0f), fill, &border, skin.F(focused ? 1.4f : 1.0f));
                textColor = kTextRgb;
                font = skin.font;
            }
            break;
        }
        default:
            break;
    }
    DrawTextLine(dc, label, textRect, font, textColor, textFlags);
}

void PaintDialogChrome(const Skin& skin, HDC dc, const RECT& rc, const wchar_t* title) {
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        Gdiplus::SolidBrush background(Gdiplus::Color(255, 26, 28, 34));
        g.FillRectangle(&background, static_cast<float>(rc.left), static_cast<float>(rc.top),
                        static_cast<float>(rc.right - rc.left), static_cast<float>(rc.bottom - rc.top));
        const float inset = skin.F(1.0f);
        const Gdiplus::Color border(72, 255, 255, 255);
        FillRoundRect(g, inset, inset, static_cast<float>(rc.right) - inset * 2.0f,
                      static_cast<float>(rc.bottom) - inset * 2.0f, skin.F(11.0f), Gdiplus::Color(0, 0, 0, 0), &border,
                      skin.F(1.0f));
        if (title != nullptr) {
            Gdiplus::Pen separator(Gdiplus::Color(38, 255, 255, 255), std::max(1.0f, skin.F(1.0f)));
            g.DrawLine(&separator, skin.F(24.0f), skin.F(48.0f), static_cast<float>(rc.right) - skin.F(24.0f),
                       skin.F(48.0f));
        }
    }
    if (title != nullptr) {
        DrawTextLine(dc, title, RECT{skin.S(24), skin.S(12), skin.S(560), skin.S(38)}, skin.title, kTextRgb,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
}

void DrawGroupPanel(const Skin& skin, HDC dc, int x, int y, int w, int h, const wchar_t* title) {
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        const Gdiplus::Color fill(255, 33, 36, 44);
        const Gdiplus::Color border(52, 255, 255, 255);
        FillRoundRect(g, static_cast<float>(skin.S(x)), static_cast<float>(skin.S(y)), static_cast<float>(skin.S(w)),
                      static_cast<float>(skin.S(h)), skin.F(9.0f), fill, &border, std::max(1.0f, skin.F(1.0f)));
    }
    DrawTextLine(dc, title, RECT{skin.S(x + 12), skin.S(y + 6), skin.S(x + w - 12), skin.S(y + 24)}, skin.semibold,
                 kGroupTitleRgb, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
}


constexpr int kIdMethodCombo = 1000;
constexpr int kIdMethodAdvanced = 1001;
constexpr int kIdScrambleCombo = 1002;
constexpr int kIdScrambleAdvanced = 1003;
constexpr int kIdAutoInject = 1010;
constexpr int kIdCloseOnInject = 1011;
constexpr int kIdStealthInject = 1012;
constexpr int kIdErasePe = 1013;
constexpr int kIdHideModule = 1014;
constexpr int kIdInjectDelay = 1015;
constexpr int kIdDelayBetween = 1016;
constexpr int kIdInjectDelayUp = 1017;
constexpr int kIdInjectDelayDown = 1018;
constexpr int kIdDelayBetweenUp = 1019;
constexpr int kIdDelayBetweenDown = 1020;
constexpr int kIdSwatchText = 1021;
constexpr int kIdSwatchBg1 = 1022;
constexpr int kIdSwatchBg2 = 1023;
constexpr int kIdViewProcessInfo = 1030;
constexpr int kIdScrambleDll = 1031;
constexpr int kIdSecureMode = 1032;
constexpr int kIdReset = 1040;

struct SettingsDialogState {
    Skin skin;
    HWND hwnd = nullptr;
    Settings* target = nullptr;
    Settings working;
    DWORD selectedPid = 0;
    Arch selectedArch = Arch::Unknown;
    bool secureMode = false;
    bool accepted = false;

    HWND methodCombo = nullptr;
    HWND scrambleCombo = nullptr;
    HWND delayEdit = nullptr;
    HWND betweenEdit = nullptr;
    HWND swatchText = nullptr;
    HWND swatchBg1 = nullptr;
    HWND swatchBg2 = nullptr;
    HWND scrambleToolButton = nullptr;
    HWND secureButton = nullptr;
};

void ApplySecureDefaults(Settings& settings) {
    settings.stealthInject = true;
    settings.method = Method::ManualMap;
    settings.erasePe = true;
    settings.scramblePreset = ScramblePreset::None;
    settings.scramble = ScrambleOptions{};
}

int ParseDelayEdit(HWND edit) {
    if (edit == nullptr) {
        return 0;
    }
    wchar_t buffer[32] = {};
    GetWindowTextW(edit, buffer, 32);
    wchar_t* end = nullptr;
    const long value = std::wcstol(buffer, &end, 10);
    if (value < 0) {
        return 0;
    }
    if (value > kInjectDelayMaxMs) {
        return kInjectDelayMaxMs;
    }
    return static_cast<int>(value);
}

void SyncEditsToWorking(SettingsDialogState& state) {
    state.working.injectDelayMs = ParseDelayEdit(state.delayEdit);
    state.working.delayBetweenMs = ParseDelayEdit(state.betweenEdit);
}

void UpdateSwatchText(HWND button, COLORREF color) {
    if (button != nullptr) {
        SetWindowTextW(button, HexColor(color).c_str());
        InvalidateRect(button, nullptr, FALSE);
    }
}

void SyncSettingsControls(SettingsDialogState& state) {
    if (state.hwnd == nullptr) {
        return;
    }
    Settings& w = state.working;
    const bool forceStealth = w.stealthInject || state.secureMode;
    if (forceStealth) {
        w.stealthInject = true;
        w.method = Method::ManualMap;
        w.erasePe = true;
    }
    const auto setEnabled = [](HWND control, bool enabled) {
        if (control == nullptr) {
            return;
        }
        if ((IsWindowEnabled(control) != FALSE) != enabled) {
            EnableWindow(control, enabled ? TRUE : FALSE);
        }
        InvalidateRect(control, nullptr, FALSE);
    };
    if (state.methodCombo != nullptr) {
        SendMessageW(state.methodCombo, CB_SETCURSEL, static_cast<WPARAM>(static_cast<int>(w.method)), 0);
        setEnabled(state.methodCombo, !forceStealth);
    }
    if (state.scrambleCombo != nullptr) {
        SendMessageW(state.scrambleCombo, CB_SETCURSEL, static_cast<WPARAM>(static_cast<int>(w.scramblePreset)), 0);
        InvalidateRect(state.scrambleCombo, nullptr, FALSE);
    }
    if (state.delayEdit != nullptr) {
        SetWindowTextW(state.delayEdit, std::to_wstring(std::clamp(w.injectDelayMs, 0, kInjectDelayMaxMs)).c_str());
    }
    if (state.betweenEdit != nullptr) {
        SetWindowTextW(state.betweenEdit, std::to_wstring(std::clamp(w.delayBetweenMs, 0, kInjectDelayMaxMs)).c_str());
    }
    UpdateSwatchText(state.swatchText, w.textColor);
    UpdateSwatchText(state.swatchBg1, w.backgroundColor1);
    UpdateSwatchText(state.swatchBg2, w.backgroundColor2);
    setEnabled(state.scrambleToolButton, w.scramble.any());
    setEnabled(state.secureButton, !state.secureMode);
    setEnabled(GetDlgItem(state.hwnd, kIdStealthInject), !state.secureMode);
    setEnabled(GetDlgItem(state.hwnd, kIdErasePe), !forceStealth);
    for (int id : {kIdAutoInject, kIdCloseOnInject, kIdHideModule}) {
        if (HWND button = GetDlgItem(state.hwnd, id)) {
            InvalidateRect(button, nullptr, FALSE);
        }
    }
    InvalidateRect(state.hwnd, nullptr, FALSE);
}

void AdjustDelay(HWND edit, int& field, int delta) {
    const int current = std::clamp(field, 0, kInjectDelayMaxMs);
    const int next = std::clamp(current + delta, 0, kInjectDelayMaxMs);
    field = next;
    if (edit != nullptr) {
        SetWindowTextW(edit, std::to_wstring(next).c_str());
    }
}

void PaintSettingsDialog(const SettingsDialogState& state, HDC dc, const RECT& rc) {
    const Skin& skin = state.skin;
    PaintDialogChrome(skin, dc, rc, L"Settings");
    DrawGroupPanel(skin, dc, 20, 56, 294, 74, L"Injection Method");
    DrawGroupPanel(skin, dc, 20, 138, 294, 74, L"Scrambling Options");
    DrawGroupPanel(skin, dc, 20, 220, 294, 148, L"Injection Options");
    DrawGroupPanel(skin, dc, 326, 56, 294, 74, L"Post-Inject Options");
    DrawGroupPanel(skin, dc, 326, 138, 294, 134, L"Theme Options");
    DrawGroupPanel(skin, dc, 326, 280, 294, 124, L"Tools");

    DrawTextLine(dc, L"Inject delay:", RECT{skin.S(32), skin.S(304), skin.S(132), skin.S(326)}, skin.font, kTextRgb,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    DrawTextLine(dc, L"Delay between:", RECT{skin.S(32), skin.S(334), skin.S(132), skin.S(356)}, skin.font, kTextRgb,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    DrawTextLine(dc, L"ms", RECT{skin.S(202), skin.S(304), skin.S(230), skin.S(326)}, skin.font, kDimRgb,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    DrawTextLine(dc, L"ms", RECT{skin.S(202), skin.S(334), skin.S(230), skin.S(356)}, skin.font, kDimRgb,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    DrawTextLine(dc, L"Text Color", RECT{skin.S(338), skin.S(168), skin.S(466), skin.S(192)}, skin.font, kTextRgb,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    DrawTextLine(dc, L"Background Color #1", RECT{skin.S(338), skin.S(198), skin.S(466), skin.S(222)}, skin.font,
                 kTextRgb, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    DrawTextLine(dc, L"Background Color #2", RECT{skin.S(338), skin.S(228), skin.S(466), skin.S(252)}, skin.font,
                 kTextRgb, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

ButtonPaint SettingsButtonSpec(const SettingsDialogState& state, int id) {
    const Settings& w = state.working;
    switch (id) {
        case IDOK: return PrimarySpec();
        case IDCANCEL: return CloseSpec();
        case kIdAutoInject: return ToggleSpec(w.autoInject);
        case kIdCloseOnInject: return ToggleSpec(w.closeOnInject);
        case kIdStealthInject: return ToggleSpec(w.stealthInject || state.secureMode, state.secureMode);
        case kIdErasePe: return ToggleSpec(w.erasePe || w.stealthInject || state.secureMode,
                                           w.stealthInject || state.secureMode);
        case kIdHideModule: return ToggleSpec(w.hideModule);
        case kIdInjectDelayUp:
        case kIdDelayBetweenUp: return SpinSpec(true);
        case kIdInjectDelayDown:
        case kIdDelayBetweenDown: return SpinSpec(false);
        case kIdSwatchText: return SwatchSpec(w.textColor);
        case kIdSwatchBg1: return SwatchSpec(w.backgroundColor1);
        case kIdSwatchBg2: return SwatchSpec(w.backgroundColor2);
        default: return NormalSpec();
    }
}

void ScrambleTool(SettingsDialogState& state) {
    if (!state.working.scramble.any()) {
        return;
    }
    std::vector<wchar_t> source(32768, L'\0');
    OPENFILENAMEW open{};
    open.lStructSize = sizeof(open);
    open.hwndOwner = state.hwnd;
    open.lpstrFilter = L"DLL files (*.dll)\0*.dll\0All files (*.*)\0*.*\0";
    open.lpstrFile = source.data();
    open.nMaxFile = static_cast<DWORD>(source.size());
    open.lpstrTitle = L"Select a DLL to scramble";
    open.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&open) == FALSE) {
        return;
    }
    const std::wstring sourcePath = source.data();
    std::wstring stem = BaseName(sourcePath);
    const size_t dot = stem.find_last_of(L'.');
    if (dot != std::wstring::npos) {
        stem.resize(dot);
    }
    std::vector<wchar_t> dest(32768, L'\0');
    const std::wstring suggested = stem + L".scrambled.dll";
    wcsncpy_s(dest.data(), dest.size(), suggested.c_str(), _TRUNCATE);
    OPENFILENAMEW save{};
    save.lStructSize = sizeof(save);
    save.hwndOwner = state.hwnd;
    save.lpstrFilter = L"DLL files (*.dll)\0*.dll\0All files (*.*)\0*.*\0";
    save.lpstrFile = dest.data();
    save.nMaxFile = static_cast<DWORD>(dest.size());
    save.lpstrTitle = L"Save scrambled DLL as";
    save.lpstrDefExt = L"dll";
    save.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&save) == FALSE) {
        return;
    }
    const std::wstring destPath = dest.data();
    std::vector<uint8_t> bytes;
    std::wstring error;
    if (!ScrambleDllFile(sourcePath, state.working.scramble, bytes, error)) {
        ShowResultDialog(state.hwnd, state.skin.dpi, false, L"Scramble failed",
                         error.empty() ? L"The DLL could not be scrambled." : error);
        return;
    }
    if (!WriteDllFile(destPath, bytes, error)) {
        ShowResultDialog(state.hwnd, state.skin.dpi, false, L"Scramble failed",
                         error.empty() ? L"The scrambled DLL could not be written." : error);
        return;
    }
    ShowResultDialog(state.hwnd, state.skin.dpi, true, L"DLL has been scrambled successfully.",
                     destPath + L"\n" + std::to_wstring(bytes.size()) + L" bytes written.");
}

void StartSecureMode(SettingsDialogState& state) {
    if (state.secureMode) {
        return;
    }
    std::vector<wchar_t> exe(1024, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    if (length == 0 || static_cast<size_t>(length) >= exe.size()) {
        ShowResultDialog(state.hwnd, state.skin.dpi, false, L"Secure Mode failed",
                         L"Cannot determine the path of Ghost.exe.");
        return;
    }
    const std::wstring exePath = exe.data();
    std::wstring commandLine = L"\"" + exePath + L"\" --secure";
    std::vector<wchar_t> cmd(commandLine.begin(), commandLine.end());
    cmd.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exePath.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi) == FALSE) {
        ShowResultDialog(state.hwnd, state.skin.dpi, false, L"Secure Mode failed",
                         L"Cannot start a new Ghost process: " + FormatWin32Error(GetLastError()));
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    ShowResultDialog(state.hwnd, state.skin.dpi, true, L"Secure Mode",
                     L"A new Ghost window was started in Secure Mode.\nStealth Inject (Manual Map with erased PE "
                     L"headers) is enforced in that window.");
}

LRESULT CALLBACK SettingsWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    SettingsDialogState* state = reinterpret_cast<SettingsDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (state == nullptr) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    switch (message) {
        case WM_CREATE:
            state->hwnd = hwnd;
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            PaintSettingsDialog(*state, dc, rc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CTLCOLOREDIT: {
            HDC dc = reinterpret_cast<HDC>(wParam);
            SetTextColor(dc, kTextRgb);
            SetBkColor(dc, kFieldRgb);
            return reinterpret_cast<LRESULT>(state->skin.fieldBrush);
        }
        case WM_MEASUREITEM: {
            auto* measure = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
            if (measure != nullptr && measure->CtlType == ODT_COMBOBOX) {
                measure->itemHeight = static_cast<UINT>(state->skin.S(26));
                measure->itemWidth = static_cast<UINT>(state->skin.S(190));
                return TRUE;
            }
            break;
        }
        case WM_DRAWITEM: {
            const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (item != nullptr && item->CtlType == ODT_BUTTON) {
                PaintDialogButton(state->skin, item, SettingsButtonSpec(*state, static_cast<int>(item->CtlID)));
                return TRUE;
            }
            if (item != nullptr && item->CtlType == ODT_COMBOBOX) {
                DrawDarkComboItem(state->skin, item);
                return TRUE;
            }
            break;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);
            Settings& w = state->working;
            switch (id) {
                case IDOK:
                    if (code == BN_CLICKED) {
                        SyncEditsToWorking(*state);
                        const LRESULT method = SendMessageW(state->methodCombo, CB_GETCURSEL, 0, 0);
                        if (method >= 0 && method <= static_cast<LRESULT>(Method::ManualMap)) {
                            w.method = static_cast<Method>(method);
                        }
                        const LRESULT preset = SendMessageW(state->scrambleCombo, CB_GETCURSEL, 0, 0);
                        if (preset >= 0 && preset <= static_cast<LRESULT>(ScramblePreset::Custom)) {
                            w.scramblePreset = static_cast<ScramblePreset>(preset);
                        }
                        if (state->secureMode) {
                            ApplySecureDefaults(w);
                        }
                        state->accepted = true;
                        DestroyWindow(hwnd);
                    }
                    return 0;
                case IDCANCEL:
                    if (code == BN_CLICKED) {
                        DestroyWindow(hwnd);
                    }
                    return 0;
                case kIdMethodCombo:
                    if (code == CBN_SELCHANGE) {
                        const LRESULT method = SendMessageW(state->methodCombo, CB_GETCURSEL, 0, 0);
                        if (method >= 0 && method <= static_cast<LRESULT>(Method::ManualMap)) {
                            w.method = static_cast<Method>(method);
                        }
                    }
                    return 0;
                case kIdScrambleCombo:
                    if (code == CBN_SELCHANGE) {
                        const LRESULT preset = SendMessageW(state->scrambleCombo, CB_GETCURSEL, 0, 0);
                        if (preset >= 0 && preset <= static_cast<LRESULT>(ScramblePreset::Custom)) {
                            w.scramblePreset = static_cast<ScramblePreset>(preset);
                            if (w.scramblePreset != ScramblePreset::Custom) {
                                w.scramble = ScrambleOptionsForPreset(w.scramblePreset);
                            }
                        }
                        SyncSettingsControls(*state);
                    }
                    return 0;
                case kIdMethodAdvanced:
                    if (code == BN_CLICKED) {
                        SyncEditsToWorking(*state);
                        ShowAdvancedSettingsDialog(hwnd, state->skin.dpi, w);
                        SyncSettingsControls(*state);
                        InvalidateRect(hwnd, nullptr, TRUE);
                    }
                    return 0;
                case kIdScrambleAdvanced:
                    if (code == BN_CLICKED) {
                        SyncEditsToWorking(*state);
                        ShowAdvancedScrambleDialog(hwnd, state->skin.dpi, w);
                        SyncSettingsControls(*state);
                        InvalidateRect(hwnd, nullptr, TRUE);
                    }
                    return 0;
                case kIdAutoInject:
                case kIdCloseOnInject:
                case kIdHideModule:
                    if (code == BN_CLICKED) {
                        if (id == kIdAutoInject) {
                            w.autoInject = !w.autoInject;
                        } else if (id == kIdCloseOnInject) {
                            w.closeOnInject = !w.closeOnInject;
                        } else {
                            w.hideModule = !w.hideModule;
                        }
                        if (HWND button = GetDlgItem(hwnd, id)) {
                            InvalidateRect(button, nullptr, FALSE);
                        }
                    }
                    return 0;
                case kIdErasePe:
                    if (code == BN_CLICKED && !w.stealthInject && !state->secureMode) {
                        w.erasePe = !w.erasePe;
                        if (HWND button = GetDlgItem(hwnd, id)) {
                            InvalidateRect(button, nullptr, FALSE);
                        }
                    }
                    return 0;
                case kIdStealthInject:
                    if (code == BN_CLICKED && !state->secureMode) {
                        w.stealthInject = !w.stealthInject;
                        SyncSettingsControls(*state);
                    }
                    return 0;
                case kIdInjectDelay:
                    if (code == EN_CHANGE) {
                        w.injectDelayMs = ParseDelayEdit(state->delayEdit);
                    }
                    return 0;
                case kIdDelayBetween:
                    if (code == EN_CHANGE) {
                        w.delayBetweenMs = ParseDelayEdit(state->betweenEdit);
                    }
                    return 0;
                case kIdInjectDelayUp:
                    if (code == BN_CLICKED) {
                        AdjustDelay(state->delayEdit, w.injectDelayMs, 100);
                    }
                    return 0;
                case kIdInjectDelayDown:
                    if (code == BN_CLICKED) {
                        AdjustDelay(state->delayEdit, w.injectDelayMs, -100);
                    }
                    return 0;
                case kIdDelayBetweenUp:
                    if (code == BN_CLICKED) {
                        AdjustDelay(state->betweenEdit, w.delayBetweenMs, 100);
                    }
                    return 0;
                case kIdDelayBetweenDown:
                    if (code == BN_CLICKED) {
                        AdjustDelay(state->betweenEdit, w.delayBetweenMs, -100);
                    }
                    return 0;
                case kIdSwatchText:
                    if (code == BN_CLICKED && PickColor(hwnd, w.textColor)) {
                        UpdateSwatchText(state->swatchText, w.textColor);
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    return 0;
                case kIdSwatchBg1:
                    if (code == BN_CLICKED && PickColor(hwnd, w.backgroundColor1)) {
                        UpdateSwatchText(state->swatchBg1, w.backgroundColor1);
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    return 0;
                case kIdSwatchBg2:
                    if (code == BN_CLICKED && PickColor(hwnd, w.backgroundColor2)) {
                        UpdateSwatchText(state->swatchBg2, w.backgroundColor2);
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    return 0;
                case kIdViewProcessInfo:
                    if (code == BN_CLICKED) {
                        SyncEditsToWorking(*state);
                        if (state->selectedPid == 0) {
                            ShowResultDialog(hwnd, state->skin.dpi, false, L"Process information",
                                             L"Select a target process in the main window first.");
                        } else {
                            ShowProcessInfoDialog(hwnd, state->skin.dpi, state->selectedPid, state->selectedArch);
                        }
                    }
                    return 0;
                case kIdScrambleDll:
                    if (code == BN_CLICKED && w.scramble.any()) {
                        ScrambleTool(*state);
                    }
                    return 0;
                case kIdSecureMode:
                    if (code == BN_CLICKED && !state->secureMode) {
                        StartSecureMode(*state);
                    }
                    return 0;
                case kIdReset:
                    if (code == BN_CLICKED) {
                        w = Settings{};
                        if (state->secureMode) {
                            ApplySecureDefaults(w);
                        }
                        SyncSettingsControls(*state);
                        RedrawWindow(hwnd, nullptr, nullptr,
                                     RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW | RDW_ERASE);
                    }
                    return 0;
                default:
                    break;
            }
            break;
        }
        case WM_NCHITTEST: {
            const LRESULT hit = DefWindowProcW(hwnd, message, wParam, lParam);
            return hit == HTCLIENT ? HTCAPTION : hit;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void CreateSettingsControls(SettingsDialogState& state) {
    const Skin& skin = state.skin;
    HWND hwnd = state.hwnd;
    const DWORD editStyle = WS_TABSTOP | ES_LEFT | ES_NUMBER | ES_AUTOHSCROLL;

    MakeButton(skin, hwnd, L"", 592, 12, 28, 28, IDCANCEL, skin.semibold);
    state.methodCombo = MakeCombo(skin, hwnd, 32, 84, 180, 220, kIdMethodCombo, kMethodNames, 5, skin.font);
    MakeButton(skin, hwnd, L"Advanced", 224, 84, 80, 26, kIdMethodAdvanced, skin.semibold);
    state.scrambleCombo = MakeCombo(skin, hwnd, 32, 166, 180, 220, kIdScrambleCombo, kScrambleNames, 5, skin.font);
    MakeButton(skin, hwnd, L"Advanced", 224, 166, 80, 26, kIdScrambleAdvanced, skin.semibold);
    MakeButton(skin, hwnd, L"Auto Inject", 30, 248, 126, 24, kIdAutoInject, skin.font);
    MakeButton(skin, hwnd, L"Close on inject", 160, 248, 142, 24, kIdCloseOnInject, skin.font);
    MakeButton(skin, hwnd, L"Stealth Inject", 30, 276, 270, 24, kIdStealthInject, skin.font);
    state.delayEdit = MakeChild(skin, hwnd, L"EDIT", L"0", editStyle, 136, 304, 44, 22, kIdInjectDelay, skin.font);
    state.betweenEdit = MakeChild(skin, hwnd, L"EDIT", L"0", editStyle, 136, 334, 44, 22, kIdDelayBetween, skin.font);
    MakeButton(skin, hwnd, L"", 181, 304, 17, 11, kIdInjectDelayUp, skin.font);
    MakeButton(skin, hwnd, L"", 181, 315, 17, 11, kIdInjectDelayDown, skin.font);
    MakeButton(skin, hwnd, L"", 181, 334, 17, 11, kIdDelayBetweenUp, skin.font);
    MakeButton(skin, hwnd, L"", 181, 345, 17, 11, kIdDelayBetweenDown, skin.font);
    MakeButton(skin, hwnd, L"Erase PE", 338, 84, 132, 24, kIdErasePe, skin.font);
    MakeButton(skin, hwnd, L"Hide Module", 472, 84, 134, 24, kIdHideModule, skin.font);
    state.swatchText = MakeButton(skin, hwnd, L"", 468, 168, 142, 24, kIdSwatchText, skin.font);
    state.swatchBg1 = MakeButton(skin, hwnd, L"", 468, 198, 142, 24, kIdSwatchBg1, skin.font);
    state.swatchBg2 = MakeButton(skin, hwnd, L"", 468, 228, 142, 24, kIdSwatchBg2, skin.font);
    MakeButton(skin, hwnd, L"View Process Information", 338, 306, 270, 26, kIdViewProcessInfo, skin.semibold);
    state.scrambleToolButton = MakeButton(skin, hwnd, L"Scramble DLL", 338, 336, 270, 26, kIdScrambleDll, skin.semibold);
    state.secureButton = MakeButton(skin, hwnd, L"Start in Secure Mode", 338, 366, 270, 26, kIdSecureMode, skin.semibold);
    MakeButton(skin, hwnd, L"Reset", 24, 426, 104, 30, kIdReset, skin.semibold);
    MakeButton(skin, hwnd, L"OK", 512, 426, 104, 30, IDOK, skin.semibold);

    SyncSettingsControls(state);
}


constexpr int kIdHideThread = 1100;
constexpr int kIdMapImports = 1101;
constexpr int kIdDisableExceptions = 1102;
constexpr int kIdDisableSeh = 1103;

struct AdvancedSettingsState {
    Skin skin;
    HWND hwnd = nullptr;
    Settings* working = nullptr;
};

void PaintAdvancedSettingsDialog(const AdvancedSettingsState& state, HDC dc, const RECT& rc) {
    const Skin& skin = state.skin;
    PaintDialogChrome(skin, dc, rc, L"Advanced Settings");
    DrawGroupPanel(skin, dc, 20, 58, 390, 72, L"General");
    DrawGroupPanel(skin, dc, 20, 142, 390, 116, L"Manual Map Options");
}

ButtonPaint AdvancedSettingsButtonSpec(const AdvancedSettingsState& state, int id) {
    const Settings& w = *state.working;
    switch (id) {
        case IDOK: return PrimarySpec();
        case IDCANCEL: return CloseSpec();
        case kIdHideThread: return ToggleSpec(w.hideThreadFromDebugger);
        case kIdMapImports: return ToggleSpec(true, true);
        case kIdDisableExceptions: return ToggleSpec(w.disableExceptionSupport);
        case kIdDisableSeh: return ToggleSpec(w.disableSehValidation);
        default: return NormalSpec();
    }
}

LRESULT CALLBACK AdvancedSettingsWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    AdvancedSettingsState* state = reinterpret_cast<AdvancedSettingsState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (state == nullptr) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    switch (message) {
        case WM_CREATE:
            state->hwnd = hwnd;
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            PaintAdvancedSettingsDialog(*state, dc, rc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DRAWITEM: {
            const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (item != nullptr && item->CtlType == ODT_BUTTON) {
                PaintDialogButton(state->skin, item, AdvancedSettingsButtonSpec(*state, static_cast<int>(item->CtlID)));
                return TRUE;
            }
            break;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);
            if (code != BN_CLICKED) {
                return 0;
            }
            Settings& w = *state->working;
            switch (id) {
                case IDOK:
                case IDCANCEL:
                    DestroyWindow(hwnd);
                    return 0;
                case kIdHideThread:
                    w.hideThreadFromDebugger = !w.hideThreadFromDebugger;
                    break;
                case kIdDisableExceptions:
                    w.disableExceptionSupport = !w.disableExceptionSupport;
                    break;
                case kIdDisableSeh:
                    w.disableSehValidation = !w.disableSehValidation;
                    break;
                default:
                    return 0;
            }
            if (HWND button = GetDlgItem(hwnd, id)) {
                InvalidateRect(button, nullptr, FALSE);
            }
            return 0;
        }
        case WM_NCHITTEST: {
            const LRESULT hit = DefWindowProcW(hwnd, message, wParam, lParam);
            return hit == HTCLIENT ? HTCAPTION : hit;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}


constexpr int kIdScrHeaderFields = 1200;
constexpr int kIdScrRemoveUseless = 1201;
constexpr int kIdScrInsertSections = 1202;
constexpr int kIdScrShiftData = 1203;
constexpr int kIdScrModifyCode = 1204;
constexpr int kIdScrRenameSections = 1205;
constexpr int kIdScrShiftMemory = 1206;
constexpr int kIdScrStripCharacteristics = 1207;
constexpr int kIdScrNewEntrypoint = 1208;
constexpr int kIdScrModifyImports = 1209;
constexpr int kIdScrRemoveDebug = 1210;
constexpr int kIdScrMoveRelocations = 1211;
constexpr int kIdScrFakeDebugDir = 1212;

struct AdvancedScrambleState {
    Skin skin;
    HWND hwnd = nullptr;
    Settings* working = nullptr;
};

bool IsLockedScrambleOption(int id) {
    return id == kIdScrModifyCode || id == kIdScrShiftMemory || id == kIdScrNewEntrypoint ||
           id == kIdScrMoveRelocations || id == kIdScrFakeDebugDir;
}

bool* ScrambleField(ScrambleOptions& options, int id) {
    switch (id) {
        case kIdScrHeaderFields: return &options.scrambleHeaders;
        case kIdScrRemoveUseless: return &options.removeUselessData;
        case kIdScrInsertSections: return &options.insertExtraSections;
        case kIdScrShiftData: return &options.shiftSectionData;
        case kIdScrRenameSections: return &options.renameSections;
        case kIdScrStripCharacteristics: return &options.stripSectionCharacteristics;
        case kIdScrModifyImports: return &options.modifyImportTable;
        case kIdScrRemoveDebug: return &options.removeDebugData;
        default: return nullptr;
    }
}

void PaintAdvancedScrambleDialog(const AdvancedScrambleState& state, HDC dc, const RECT& rc) {
    const Skin& skin = state.skin;
    PaintDialogChrome(skin, dc, rc, L"Advanced Scramble Settings");
    DrawGroupPanel(skin, dc, 20, 58, 294, 86, L"Header Options");
    DrawGroupPanel(skin, dc, 20, 156, 294, 230, L"Section Options");
    DrawGroupPanel(skin, dc, 326, 58, 294, 160, L"Directory Options");
}

ButtonPaint AdvancedScrambleButtonSpec(const AdvancedScrambleState& state, int id) {
    if (id == IDOK) {
        return PrimarySpec();
    }
    if (id == IDCANCEL) {
        return CloseSpec();
    }
    if (IsLockedScrambleOption(id)) {
        return ToggleSpec(false, true);
    }
    if (bool* field = ScrambleField(state.working->scramble, id)) {
        return ToggleSpec(*field);
    }
    return NormalSpec();
}

LRESULT CALLBACK AdvancedScrambleWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    AdvancedScrambleState* state = reinterpret_cast<AdvancedScrambleState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (state == nullptr) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    switch (message) {
        case WM_CREATE:
            state->hwnd = hwnd;
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            PaintAdvancedScrambleDialog(*state, dc, rc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DRAWITEM: {
            const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (item != nullptr && item->CtlType == ODT_BUTTON) {
                PaintDialogButton(state->skin, item, AdvancedScrambleButtonSpec(*state, static_cast<int>(item->CtlID)));
                return TRUE;
            }
            break;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);
            if (code != BN_CLICKED) {
                return 0;
            }
            if (id == IDOK || id == IDCANCEL) {
                DestroyWindow(hwnd);
                return 0;
            }
            if (IsLockedScrambleOption(id)) {
                return 0;
            }
            if (bool* field = ScrambleField(state->working->scramble, id)) {
                *field = !*field;
                state->working->scramblePreset = ScramblePreset::Custom;
                if (HWND button = GetDlgItem(hwnd, id)) {
                    InvalidateRect(button, nullptr, FALSE);
                }
            }
            return 0;
        }
        case WM_NCHITTEST: {
            const LRESULT hit = DefWindowProcW(hwnd, message, wParam, lParam);
            return hit == HTCLIENT ? HTCAPTION : hit;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}


constexpr int kIdProcTabModules = 1300;
constexpr int kIdProcTabThreads = 1301;
constexpr int kIdProcList = 1302;
constexpr int kIdProcUnload = 1303;
constexpr int kIdProcKill = 1304;
constexpr int kIdProcClose = 1305;

struct ProcThreadRow {
    DWORD tid = 0;
    uintptr_t startAddress = 0;
    bool hasStart = false;
    int priority = 0;
    bool hasPriority = false;
};

struct ProcessInfoState {
    Skin skin;
    HWND hwnd = nullptr;
    DWORD pid = 0;
    Arch arch = Arch::Unknown;
    std::wstring processName;
    std::wstring imagePath;
    HICON processIcon = nullptr;
    uintptr_t mainModuleBase = 0;
    std::vector<ModuleEntry> modules;
    std::vector<ProcThreadRow> threads;
    int tab = 0;
    bool processGone = false;
    HWND tabModules = nullptr;
    HWND tabThreads = nullptr;
    HWND list = nullptr;
    HWND unloadButton = nullptr;
    HWND killButton = nullptr;
    HWND closeButton = nullptr;
};

using PfnNtQueryInformationThread = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);

bool IsProcessAlive(DWORD pid) {
    UniqueHandle process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process) {
        return GetLastError() == ERROR_ACCESS_DENIED;
    }
    return WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT;
}

void FillThreadInfo(ProcThreadRow& row) {
    UniqueHandle thread(OpenThread(THREAD_QUERY_INFORMATION, FALSE, row.tid));
    if (!thread) {
        thread.reset(OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, row.tid));
    }
    if (!thread) {
        return;
    }
    const int priority = GetThreadPriority(thread.get());
    if (priority != THREAD_PRIORITY_ERROR_RETURN) {
        row.priority = priority;
        row.hasPriority = true;
    }
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll == nullptr) {
        return;
    }
    const auto query = ProcAddressAs<PfnNtQueryInformationThread>(ntdll, "NtQueryInformationThread");
    if (query == nullptr) {
        return;
    }
    PVOID start = nullptr;
    ULONG returned = 0;
    const LONG status = query(thread.get(), 9, &start, static_cast<ULONG>(sizeof(start)), &returned);
    if (status >= 0 && start != nullptr) {
        row.startAddress = reinterpret_cast<uintptr_t>(start);
        row.hasStart = true;
    }
}

const wchar_t* PriorityName(int priority) {
    switch (priority) {
        case THREAD_PRIORITY_TIME_CRITICAL: return L"Time critical";
        case THREAD_PRIORITY_HIGHEST: return L"Highest";
        case THREAD_PRIORITY_ABOVE_NORMAL: return L"Above normal";
        case THREAD_PRIORITY_NORMAL: return L"Normal";
        case THREAD_PRIORITY_BELOW_NORMAL: return L"Below normal";
        case THREAD_PRIORITY_LOWEST: return L"Lowest";
        case THREAD_PRIORITY_IDLE: return L"Idle";
        default: return L"Unknown";
    }
}

int SelectedModuleIndex(const ProcessInfoState& state) {
    if (state.tab != 0 || state.list == nullptr) {
        return -1;
    }
    const LRESULT selection = SendMessageW(state.list, LB_GETCURSEL, 0, 0);
    if (selection < 0) {
        return -1;
    }
    const LRESULT data = SendMessageW(state.list, LB_GETITEMDATA, static_cast<WPARAM>(selection), 0);
    if (data < 0) {
        return -1;
    }
    const size_t index = static_cast<size_t>(data);
    if (index >= state.modules.size()) {
        return -1;
    }
    return static_cast<int>(index);
}

void UpdateProcessInfoButtons(ProcessInfoState& state) {
    const int moduleIndex = SelectedModuleIndex(state);
    const bool canUnload = !state.processGone && state.arch == kInjectorArch && moduleIndex >= 0 &&
                           state.modules[static_cast<size_t>(moduleIndex)].base != state.mainModuleBase;
    const auto setEnabled = [](HWND control, bool enabled) {
        if (control == nullptr) {
            return;
        }
        if ((IsWindowEnabled(control) != FALSE) != enabled) {
            EnableWindow(control, enabled ? TRUE : FALSE);
        }
        InvalidateRect(control, nullptr, FALSE);
    };
    setEnabled(state.unloadButton, canUnload);
    setEnabled(state.killButton, !state.processGone);
    setEnabled(state.tabModules, true);
    setEnabled(state.tabThreads, true);
    if (state.tabModules != nullptr) {
        InvalidateRect(state.tabModules, nullptr, FALSE);
    }
    if (state.tabThreads != nullptr) {
        InvalidateRect(state.tabThreads, nullptr, FALSE);
    }
    if (state.hwnd != nullptr) {
        InvalidateRect(state.hwnd, nullptr, FALSE);
    }
}

void RefreshProcessInfo(ProcessInfoState& state) {
    state.processGone = !IsProcessAlive(state.pid);
    state.modules.clear();
    state.threads.clear();
    state.mainModuleBase = 0;
    if (!state.processGone) {
        if (!EnumerateModules(state.pid, state.modules)) {
            state.modules.clear();
        }
        std::vector<ThreadEntry> entries;
        if (EnumerateThreads(state.pid, entries)) {
            state.threads.reserve(entries.size());
            for (const ThreadEntry& entry : entries) {
                ProcThreadRow row;
                row.tid = entry.tid;
                FillThreadInfo(row);
                state.threads.push_back(row);
            }
        }
    }
    if (!state.modules.empty()) {
        state.mainModuleBase = state.modules.front().base;
    }
    if (state.list != nullptr) {
        SendMessageW(state.list, LB_RESETCONTENT, 0, 0);
        if (state.tab == 0) {
            for (size_t i = 0; i < state.modules.size(); ++i) {
                const LRESULT index = SendMessageW(state.list, LB_ADDSTRING, 0,
                                                   reinterpret_cast<LPARAM>(state.modules[i].name.c_str()));
                if (index != LB_ERR && index != LB_ERRSPACE) {
                    SendMessageW(state.list, LB_SETITEMDATA, static_cast<WPARAM>(index), static_cast<LPARAM>(i));
                }
            }
        } else {
            for (size_t i = 0; i < state.threads.size(); ++i) {
                const std::wstring label = std::to_wstring(state.threads[i].tid);
                const LRESULT index = SendMessageW(state.list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
                if (index != LB_ERR && index != LB_ERRSPACE) {
                    SendMessageW(state.list, LB_SETITEMDATA, static_cast<WPARAM>(index), static_cast<LPARAM>(i));
                }
            }
        }
        InvalidateRect(state.list, nullptr, TRUE);
    }
    UpdateProcessInfoButtons(state);
}

HICON ExtractTargetIcon(const std::wstring& imagePath, int size) {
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

void PaintProcessInfo(const ProcessInfoState& state, HDC dc, const RECT& rc) {
    const Skin& skin = state.skin;
    PaintDialogChrome(skin, dc, rc, nullptr);
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        Gdiplus::Pen separator(Gdiplus::Color(38, 255, 255, 255), std::max(1.0f, skin.F(1.0f)));
        g.DrawLine(&separator, skin.F(24.0f), skin.F(102.0f), static_cast<float>(rc.right) - skin.F(24.0f),
                   skin.F(102.0f));
        if (state.processIcon == nullptr) {
            const Gdiplus::Color chip(255, 226, 86, 62);
            FillRoundRect(g, skin.F(24.0f), skin.F(20.0f), skin.F(44.0f), skin.F(44.0f), skin.F(10.0f), chip, nullptr,
                          0.0f);
        }
        const Gdiplus::Color panel(255, 33, 36, 44);
        const Gdiplus::Color border(40, 255, 255, 255);
        FillRoundRect(g, skin.F(20.0f), skin.F(148.0f), skin.F(520.0f), skin.F(196.0f), skin.F(9.0f), panel, &border,
                      std::max(1.0f, skin.F(1.0f)));
    }
    if (state.processIcon != nullptr) {
        DrawIconEx(dc, skin.S(24), skin.S(20), state.processIcon, skin.S(44), skin.S(44), 0, nullptr, DI_NORMAL);
    } else {
        wchar_t letter[2] = {L'?', L'\0'};
        if (!state.processName.empty()) {
            letter[0] = static_cast<wchar_t>(std::towupper(state.processName[0]));
        }
        DrawTextLine(dc, letter, RECT{skin.S(24), skin.S(20), skin.S(68), skin.S(64)}, skin.title, RGB(255, 255, 255),
                     DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    DrawTextLine(dc, state.processName, RECT{skin.S(80), skin.S(14), skin.S(536), skin.S(40)}, skin.title, kTextRgb,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    DrawTextLine(dc, state.imagePath, RECT{skin.S(80), skin.S(42), skin.S(536), skin.S(60)}, skin.smallFont, kDimRgb,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS | DT_NOPREFIX);
    if (state.processGone) {
        DrawTextLine(dc, L"Process is no longer running.", RECT{skin.S(24), skin.S(72), skin.S(536), skin.S(94)},
                     skin.font, kDimRgb, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    } else {
        DrawTextLine(dc, Format(L"Process ID 0x%lX (%lu)", static_cast<unsigned long>(state.pid),
                                static_cast<unsigned long>(state.pid)),
                     RECT{skin.S(24), skin.S(72), skin.S(300), skin.S(94)}, skin.font, kTextRgb,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        DrawTextLine(dc, Format(L"Modules: %d", static_cast<int>(state.modules.size())),
                     RECT{skin.S(306), skin.S(72), skin.S(416), skin.S(94)}, skin.font, kTextRgb,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        DrawTextLine(dc, Format(L"Threads: %d", static_cast<int>(state.threads.size())),
                     RECT{skin.S(420), skin.S(72), skin.S(536), skin.S(94)}, skin.font, kTextRgb,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    const UINT headerFlags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX;
    if (state.tab == 0) {
        DrawTextLine(dc, L"Module Name", RECT{skin.S(36), skin.S(153), skin.S(276), skin.S(173)}, skin.smallFont, kDimRgb,
                     headerFlags);
        DrawTextLine(dc, L"Module Base", RECT{skin.S(288), skin.S(153), skin.S(408), skin.S(173)}, skin.smallFont, kDimRgb,
                     headerFlags);
        DrawTextLine(dc, L"Module Size", RECT{skin.S(412), skin.S(153), skin.S(528), skin.S(173)}, skin.smallFont, kDimRgb,
                     headerFlags);
    } else {
        DrawTextLine(dc, L"Thread ID", RECT{skin.S(36), skin.S(153), skin.S(156), skin.S(173)}, skin.smallFont, kDimRgb,
                     headerFlags);
        DrawTextLine(dc, L"Start Address", RECT{skin.S(180), skin.S(153), skin.S(390), skin.S(173)}, skin.smallFont, kDimRgb,
                     headerFlags);
        DrawTextLine(dc, L"Priority", RECT{skin.S(390), skin.S(153), skin.S(528), skin.S(173)}, skin.smallFont, kDimRgb,
                     headerFlags);
    }
}

void DrawProcessListItem(const ProcessInfoState& state, const DRAWITEMSTRUCT* item) {
    const Skin& skin = state.skin;
    HDC dc = item->hDC;
    const RECT rc = item->rcItem;
    const bool selected = (item->itemState & ODS_SELECTED) != 0;
    const bool disabled = (item->itemState & ODS_DISABLED) != 0;
    SetBkColor(dc, selected ? RGB(62, 66, 80) : kPanelRgb);
    ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &rc, nullptr, 0, nullptr);
    const size_t index = static_cast<size_t>(item->itemData);
    const COLORREF color = disabled ? kDimRgb : kTextRgb;
    const UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX;
    const LONG left = rc.left;
    if (state.tab == 0) {
        if (index >= state.modules.size()) {
            return;
        }
        const ModuleEntry& module = state.modules[index];
        DrawTextLine(dc, module.name, RECT{left + skin.S(12), rc.top, left + skin.S(252), rc.bottom}, skin.font, color,
                     flags);
        DrawTextLine(dc, Format(L"0x%llX", static_cast<unsigned long long>(module.base)),
                     RECT{left + skin.S(264), rc.top, left + skin.S(384), rc.bottom}, skin.font, color, flags);
        DrawTextLine(dc, Format(L"0x%lX", static_cast<unsigned long>(module.size)),
                     RECT{left + skin.S(388), rc.top, rc.right - skin.S(8), rc.bottom}, skin.font, color, flags);
    } else {
        if (index >= state.threads.size()) {
            return;
        }
        const ProcThreadRow& row = state.threads[index];
        DrawTextLine(dc, std::to_wstring(row.tid), RECT{left + skin.S(12), rc.top, left + skin.S(150), rc.bottom},
                     skin.font, color, flags);
        DrawTextLine(dc, row.hasStart ? Format(L"0x%llX", static_cast<unsigned long long>(row.startAddress)) : L"n/a",
                     RECT{left + skin.S(156), rc.top, left + skin.S(366), rc.bottom}, skin.font, color, flags);
        DrawTextLine(dc, row.hasPriority ? PriorityName(row.priority) : L"n/a",
                     RECT{left + skin.S(366), rc.top, rc.right - skin.S(8), rc.bottom}, skin.font, color, flags);
    }
}

ButtonPaint ProcessInfoButtonSpec(const ProcessInfoState& state, int id) {
    switch (id) {
        case IDCANCEL: return CloseSpec();
        case kIdProcTabModules: return TabSpec(state.tab == 0);
        case kIdProcTabThreads: return TabSpec(state.tab == 1);
        default: return NormalSpec();
    }
}

void UnloadSelectedModule(ProcessInfoState& state) {
    const int index = SelectedModuleIndex(state);
    if (index < 0 || state.processGone || state.arch != kInjectorArch) {
        return;
    }
    const ModuleEntry module = state.modules[static_cast<size_t>(index)];
    if (module.base == state.mainModuleBase) {
        return;
    }
    const auto fail = [&state](const std::wstring& detail) {
        ShowResultDialog(state.hwnd, state.skin.dpi, false, L"Unload failed", detail);
    };
    TargetProcess target;
    std::wstring error;
    if (!target.Open(state.pid, error)) {
        fail(error);
        return;
    }
    uintptr_t freeLibrary = 0;
    if (!target.ResolveImport(L"kernel32.dll", "FreeLibrary", freeLibrary, [](const std::wstring&) {}, error)) {
        fail(L"Cannot resolve FreeLibrary in the target process: " + error);
        return;
    }
    UniqueHandle thread(CreateRemoteThread(target.handle(), nullptr, 0,
                                           reinterpret_cast<LPTHREAD_START_ROUTINE>(freeLibrary),
                                           reinterpret_cast<LPVOID>(module.base), 0, nullptr));
    if (!thread) {
        fail(L"CreateRemoteThread failed: " + FormatWin32Error(GetLastError()));
        return;
    }
    const DWORD wait = WaitForSingleObject(thread.get(), 5000);
    if (wait == WAIT_TIMEOUT) {
        RefreshProcessInfo(state);
        fail(L"Timed out waiting for FreeLibrary in the target process.");
        return;
    }
    DWORD exitCode = 0;
    GetExitCodeThread(thread.get(), &exitCode);
    RefreshProcessInfo(state);
    if (exitCode == 0) {
        fail(module.name + L" is still loaded: FreeLibrary returned FALSE.");
        return;
    }
    ShowResultDialog(state.hwnd, state.skin.dpi, true, L"Module unloaded",
                     module.name + L" was unloaded from the target process.");
}

void KillTargetProcess(ProcessInfoState& state) {
    if (state.processGone) {
        return;
    }
    const auto fail = [&state](const std::wstring& detail) {
        ShowResultDialog(state.hwnd, state.skin.dpi, false, L"Kill failed", detail);
    };
    UniqueHandle process(
        OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, state.pid));
    if (!process) {
        RefreshProcessInfo(state);
        fail(L"OpenProcess failed: " + FormatWin32Error(GetLastError()));
        return;
    }
    if (TerminateProcess(process.get(), 1) == FALSE) {
        RefreshProcessInfo(state);
        fail(L"TerminateProcess failed: " + FormatWin32Error(GetLastError()));
        return;
    }
    WaitForSingleObject(process.get(), 5000);
    RefreshProcessInfo(state);
}

LRESULT CALLBACK ProcessInfoWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    ProcessInfoState* state = reinterpret_cast<ProcessInfoState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (state == nullptr) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    switch (message) {
        case WM_CREATE:
            state->hwnd = hwnd;
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            PaintProcessInfo(*state, dc, rc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CTLCOLORLISTBOX: {
            HDC dc = reinterpret_cast<HDC>(wParam);
            SetTextColor(dc, kTextRgb);
            SetBkColor(dc, kPanelRgb);
            return reinterpret_cast<LRESULT>(state->skin.panelBrush);
        }
        case WM_MEASUREITEM: {
            auto* measure = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
            if (measure != nullptr && measure->CtlType == ODT_LISTBOX) {
                measure->itemHeight = static_cast<UINT>(state->skin.S(24));
                return TRUE;
            }
            break;
        }
        case WM_DRAWITEM: {
            const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (item != nullptr && item->CtlType == ODT_LISTBOX) {
                DrawProcessListItem(*state, item);
                return TRUE;
            }
            if (item != nullptr && item->CtlType == ODT_BUTTON) {
                PaintDialogButton(state->skin, item, ProcessInfoButtonSpec(*state, static_cast<int>(item->CtlID)));
                return TRUE;
            }
            break;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);
            if (id == kIdProcList && code == LBN_SELCHANGE) {
                UpdateProcessInfoButtons(*state);
                return 0;
            }
            if (code != BN_CLICKED) {
                return 0;
            }
            switch (id) {
                case IDCANCEL:
                case kIdProcClose:
                    DestroyWindow(hwnd);
                    return 0;
                case kIdProcTabModules:
                    if (state->tab != 0) {
                        state->tab = 0;
                        RefreshProcessInfo(*state);
                    }
                    return 0;
                case kIdProcTabThreads:
                    if (state->tab != 1) {
                        state->tab = 1;
                        RefreshProcessInfo(*state);
                    }
                    return 0;
                case kIdProcUnload:
                    UnloadSelectedModule(*state);
                    return 0;
                case kIdProcKill:
                    KillTargetProcess(*state);
                    return 0;
                default:
                    return 0;
            }
        }
        case WM_NCHITTEST: {
            const LRESULT hit = DefWindowProcW(hwnd, message, wParam, lParam);
            return hit == HTCLIENT ? HTCAPTION : hit;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

}

bool ShowSettingsDialog(HWND owner, UINT dpi, Settings& settings, DWORD selectedPid, Arch selectedArch,
                        bool secureMode) {
    if (!EnsureWindowClass(kSettingsClass, SettingsWindowProc)) {
        return false;
    }
    SettingsDialogState state;
    if (!InitSkin(state.skin, dpi)) {
        FreeSkin(state.skin);
        return false;
    }
    state.target = &settings;
    state.working = settings;
    state.selectedPid = selectedPid;
    state.selectedArch = selectedArch;
    state.secureMode = secureMode;
    if (secureMode) {
        ApplySecureDefaults(state.working);
    }
    const int width = state.skin.S(640);
    const int height = state.skin.S(478);
    int x = 0;
    int y = 0;
    CenterOver(owner, width, height, x, y);
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_CONTROLPARENT, kSettingsClass, L"Settings", WS_POPUP, x, y, width,
                                height, owner, nullptr, GetModuleHandleW(nullptr), &state);
    if (hwnd == nullptr) {
        FreeSkin(state.skin);
        return false;
    }
    ApplyRoundedRegion(state.skin, hwnd, width, height);
    CreateSettingsControls(state);
    RunModal(hwnd, owner);
    const bool accepted = state.accepted;
    if (accepted) {
        settings = state.working;
    }
    FreeSkin(state.skin);
    return accepted;
}

void ShowAdvancedSettingsDialog(HWND owner, UINT dpi, Settings& settings) {
    if (!EnsureWindowClass(kAdvancedSettingsClass, AdvancedSettingsWindowProc)) {
        return;
    }
    AdvancedSettingsState state;
    if (!InitSkin(state.skin, dpi)) {
        FreeSkin(state.skin);
        return;
    }
    state.working = &settings;
    const int width = state.skin.S(430);
    const int height = state.skin.S(314);
    int x = 0;
    int y = 0;
    CenterOver(owner, width, height, x, y);
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_CONTROLPARENT, kAdvancedSettingsClass, L"Advanced Settings",
                                WS_POPUP, x, y, width, height, owner, nullptr, GetModuleHandleW(nullptr), &state);
    if (hwnd == nullptr) {
        FreeSkin(state.skin);
        return;
    }
    ApplyRoundedRegion(state.skin, hwnd, width, height);
    const Skin& skin = state.skin;
    MakeButton(skin, hwnd, L"", 382, 12, 28, 28, IDCANCEL, skin.semibold);
    MakeButton(skin, hwnd, L"Hide threads from debugger", 32, 86, 366, 24, kIdHideThread, skin.font);
    MakeButton(skin, hwnd, L"Manually map imports", 32, 168, 366, 24, kIdMapImports, skin.font);
    MakeButton(skin, hwnd, L"Disable exception support", 32, 196, 366, 24, kIdDisableExceptions, skin.font);
    MakeButton(skin, hwnd, L"Disable SEH handler validation", 32, 224, 366, 24, kIdDisableSeh, skin.font);
    if (HWND lockedImports = GetDlgItem(hwnd, kIdMapImports)) {
        EnableWindow(lockedImports, FALSE);
    }
    MakeButton(skin, hwnd, L"OK", 314, 270, 96, 28, IDOK, skin.semibold);
    RunModal(hwnd, owner);
    FreeSkin(state.skin);
}

void ShowAdvancedScrambleDialog(HWND owner, UINT dpi, Settings& settings) {
    if (!EnsureWindowClass(kAdvancedScrambleClass, AdvancedScrambleWindowProc)) {
        return;
    }
    AdvancedScrambleState state;
    if (!InitSkin(state.skin, dpi)) {
        FreeSkin(state.skin);
        return;
    }
    state.working = &settings;
    const int width = state.skin.S(640);
    const int height = state.skin.S(446);
    int x = 0;
    int y = 0;
    CenterOver(owner, width, height, x, y);
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_CONTROLPARENT, kAdvancedScrambleClass,
                                L"Advanced Scramble Settings", WS_POPUP, x, y, width, height, owner, nullptr,
                                GetModuleHandleW(nullptr), &state);
    if (hwnd == nullptr) {
        FreeSkin(state.skin);
        return;
    }
    ApplyRoundedRegion(state.skin, hwnd, width, height);
    const Skin& skin = state.skin;
    MakeButton(skin, hwnd, L"", 592, 12, 28, 28, IDCANCEL, skin.semibold);

    MakeButton(skin, hwnd, L"Scramble header fields", 32, 84, 270, 24, kIdScrHeaderFields, skin.font);
    MakeButton(skin, hwnd, L"Remove useless data", 32, 112, 270, 24, kIdScrRemoveUseless, skin.font);

    MakeButton(skin, hwnd, L"Insert extra sections", 32, 182, 270, 24, kIdScrInsertSections, skin.font);
    MakeButton(skin, hwnd, L"Shift section data", 32, 210, 270, 24, kIdScrShiftData, skin.font);
    MakeButton(skin, hwnd, L"Modify assembly code", 32, 238, 270, 24, kIdScrModifyCode, skin.font);
    MakeButton(skin, hwnd, L"Rename sections", 32, 266, 270, 24, kIdScrRenameSections, skin.font);
    MakeButton(skin, hwnd, L"Shift section memory", 32, 294, 270, 24, kIdScrShiftMemory, skin.font);
    MakeButton(skin, hwnd, L"Strip section characteristics", 32, 322, 270, 24, kIdScrStripCharacteristics, skin.font);
    MakeButton(skin, hwnd, L"Create new entrypoint", 32, 350, 270, 24, kIdScrNewEntrypoint, skin.font);

    MakeButton(skin, hwnd, L"Modify import table", 338, 84, 270, 24, kIdScrModifyImports, skin.font);
    MakeButton(skin, hwnd, L"Remove debug data", 338, 112, 270, 24, kIdScrRemoveDebug, skin.font);
    MakeButton(skin, hwnd, L"Move relocation table", 338, 140, 270, 24, kIdScrMoveRelocations, skin.font);
    MakeButton(skin, hwnd, L"Create fake debug directory", 338, 168, 270, 24, kIdScrFakeDebugDir, skin.font);

    for (int id : {kIdScrModifyCode, kIdScrShiftMemory, kIdScrNewEntrypoint, kIdScrMoveRelocations, kIdScrFakeDebugDir}) {
        if (HWND locked = GetDlgItem(hwnd, id)) {
            EnableWindow(locked, FALSE);
        }
    }
    MakeButton(skin, hwnd, L"OK", 512, 402, 104, 28, IDOK, skin.semibold);
    RunModal(hwnd, owner);
    FreeSkin(state.skin);
}

void ShowProcessInfoDialog(HWND owner, UINT dpi, DWORD pid, Arch arch) {
    if (pid == 0 || !EnsureWindowClass(kProcessInfoClass, ProcessInfoWindowProc)) {
        return;
    }
    ProcessInfoState state;
    if (!InitSkin(state.skin, dpi)) {
        FreeSkin(state.skin);
        return;
    }
    state.pid = pid;
    state.arch = arch;
    GetProcessImagePath(pid, state.imagePath);
    state.processName = state.imagePath.empty() ? L"PID " + std::to_wstring(pid) : BaseName(state.imagePath);
    const int width = state.skin.S(560);
    const int height = state.skin.S(398);
    int x = 0;
    int y = 0;
    CenterOver(owner, width, height, x, y);
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_CONTROLPARENT, kProcessInfoClass, state.processName.c_str(),
                                WS_POPUP, x, y, width, height, owner, nullptr, GetModuleHandleW(nullptr), &state);
    if (hwnd == nullptr) {
        FreeSkin(state.skin);
        return;
    }
    ApplyRoundedRegion(state.skin, hwnd, width, height);
    const Skin& skin = state.skin;
    const DWORD listStyle =
        LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP;
    MakeButton(skin, hwnd, L"", 512, 14, 28, 28, IDCANCEL, skin.semibold);
    state.tabModules = MakeButton(skin, hwnd, L"Modules", 24, 112, 110, 28, kIdProcTabModules, skin.semibold);
    state.tabThreads = MakeButton(skin, hwnd, L"Threads", 140, 112, 110, 28, kIdProcTabThreads, skin.semibold);
    state.list = MakeChild(skin, hwnd, L"LISTBOX", L"", listStyle, 24, 174, 512, 164, kIdProcList, skin.font);
    if (state.list != nullptr) {
        SendMessageW(state.list, LB_SETITEMHEIGHT, 0, skin.S(24));
    }
    state.unloadButton = MakeButton(skin, hwnd, L"Unload Module", 20, 352, 140, 28, kIdProcUnload, skin.semibold);
    state.killButton = MakeButton(skin, hwnd, L"Kill Process", 168, 352, 120, 28, kIdProcKill, skin.semibold);
    state.closeButton = MakeButton(skin, hwnd, L"Close", 440, 352, 100, 28, kIdProcClose, skin.semibold);

    state.processIcon = ExtractTargetIcon(state.imagePath, state.skin.S(44));
    RefreshProcessInfo(state);
    RunModal(hwnd, owner);
    if (state.processIcon != nullptr) {
        DestroyIcon(state.processIcon);
    }
    FreeSkin(state.skin);
}
