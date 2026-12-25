#include "gui_internal.h"

#include <algorithm>
#include <objidl.h>

namespace Gdiplus {
using std::max;
using std::min;
}
#include <gdiplus.h>

namespace {

bool LightText(const GuiState& state) {
    const COLORREF c = state.settings.textColor;
    return (GetRValue(c) * 299 + GetGValue(c) * 587 + GetBValue(c) * 114) / 1000 > 150;
}

Gdiplus::Color CardFillColor(const GuiState& state) {
    return LightText(state) ? Gdiplus::Color(168, 24, 27, 34) : Gdiplus::Color(132, 251, 250, 247);
}

float F(const GuiState& state, float value) {
    return value * static_cast<float>(state.dpi) / 96.0f;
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
        AddRoundRect(inner, x + inset, y + inset, w - borderWidth, h - borderWidth,
                     std::max(0.0f, radius - inset));
        Gdiplus::Pen pen(*border, borderWidth);
        g.DrawPath(&pen, &inner);
    }
}

void DrawCheckGlyph(Gdiplus::Graphics& g, float x, float y, float size, bool checked, bool disabled) {
    const float radius = size * 0.28f;
    if (checked) {
        const Gdiplus::Color fill = disabled ? Gdiplus::Color(255, 158, 166, 178) : Gdiplus::Color(255, 47, 111, 237);
        FillRoundRect(g, x, y, size, size, radius, fill, nullptr, 0.0f);
        const Gdiplus::Color mark = disabled ? Gdiplus::Color(230, 238, 240, 244) : Gdiplus::Color(255, 255, 255, 255);
        Gdiplus::Pen pen(mark, std::max(1.5f, size * 0.14f));
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        pen.SetLineJoin(Gdiplus::LineJoinRound);
        const Gdiplus::PointF points[3] = {
            Gdiplus::PointF(x + size * 0.24f, y + size * 0.52f),
            Gdiplus::PointF(x + size * 0.43f, y + size * 0.71f),
            Gdiplus::PointF(x + size * 0.77f, y + size * 0.31f),
        };
        g.DrawLines(&pen, points, 3);
    } else {
        const Gdiplus::Color fill = disabled ? Gdiplus::Color(90, 255, 255, 255) : Gdiplus::Color(150, 255, 255, 255);
        const Gdiplus::Color border = disabled ? Gdiplus::Color(120, 110, 114, 124) : Gdiplus::Color(200, 96, 101, 114);
        FillRoundRect(g, x, y, size, size, radius, fill, &border, std::max(1.2f, size * 0.10f));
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

void PaintBackdrop(GuiState& state, HDC dc, HWND hwnd, const RECT& rc, bool underlay) {
    const int width = rc.right - rc.left;
    const int height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) {
        return;
    }
    POINT origin{0, 0};
    MapWindowPoints(hwnd, state.window, &origin, 1);
    if (state.backgroundDc != nullptr) {
        BitBlt(dc, rc.left, rc.top, width, height, state.backgroundDc, origin.x + rc.left, origin.y + rc.top,
               SRCCOPY);
    } else if (state.whiteBrush != nullptr) {
        RECT fill = rc;
        FillRect(dc, &fill, state.whiteBrush);
    }
    if (underlay) {
        Gdiplus::Graphics g(dc);
        Gdiplus::SolidBrush brush(CardFillColor(state));
        g.FillRectangle(&brush, static_cast<float>(rc.left), static_cast<float>(rc.top),
                        static_cast<float>(width), static_cast<float>(height));
    }
}

bool IsHeaderControl(int id) {
    return id == IDC_PROCESS || id == IDC_REFRESH;
}

bool IsPanelControl(int id) {
    return id == IDC_ADD || id == IDC_TOGGLE_DLL || id == IDC_REMOVE || id == IDC_CLEAR || id == IDC_DLL_LIST;
}

bool IsToggle(int id) {
    return id == IDC_ERASE || id == IDC_CLOSE_AFTER;
}

bool ToggleChecked(const GuiState& state, int id) {
    return id == IDC_ERASE ? state.eraseChecked : state.closeChecked;
}

const wchar_t* ButtonLabel(int id) {
    switch (id) {
        case IDC_REFRESH: return L"Select";
        case IDC_ADD: return L"Add DLL";
        case IDC_TOGGLE_DLL: return L"Enable / Disable";
        case IDC_REMOVE: return L"Remove";
        case IDC_CLEAR: return L"Clear";
        case IDC_ERASE: return L"Erase PE headers";
        case IDC_CLOSE_AFTER: return L"Close after inject";
        case IDC_INJECT: return L"Inject";
        case IDC_ABOUT: return L"About";
        case IDC_HELP_BUTTON: return L"Help";
        case IDC_SETTINGS: return L"Settings";
        default: return L"";
    }
}

void DrawButton(GuiState& state, const DRAWITEMSTRUCT* item) {
    const int id = static_cast<int>(item->CtlID);
    HWND hwnd = item->hwndItem;
    HDC dc = item->hDC;
    const RECT rc = item->rcItem;
    PaintBackdrop(state, dc, hwnd, rc, IsHeaderControl(id) || IsPanelControl(id));

    const bool disabled = (item->itemState & ODS_DISABLED) != 0;
    const bool pressed = (item->itemState & ODS_SELECTED) != 0;
    const bool focused = (item->itemState & ODS_FOCUS) != 0;

    const float pad = F(state, 1.0f);
    const float x = static_cast<float>(rc.left) + pad;
    const float y = static_cast<float>(rc.top) + pad;
    const float w = static_cast<float>(rc.right - rc.left) - pad * 2.0f;
    const float h = static_cast<float>(rc.bottom - rc.top) - pad * 2.0f;

    const bool dark = LightText(state);
    const COLORREF dimText = dark ? RGB(120, 125, 140) : RGB(108, 112, 120);
    COLORREF textColor = state.settings.textColor;
    HFONT font = state.semiboldFont;
    RECT textRect = rc;
    UINT textFlags = DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX;

    if (IsToggle(id)) {
        const bool checked = ToggleChecked(state, id);
        const float radius = F(state, 7.0f);
        Gdiplus::Color fill;
        Gdiplus::Color border;
        if (dark) {
            if (checked) {
                fill = disabled ? Gdiplus::Color(140, 58, 72, 110) : Gdiplus::Color(210, 52, 84, 170);
                border = disabled ? Gdiplus::Color(110, 90, 110, 160) : Gdiplus::Color(225, 110, 150, 240);
            } else {
                fill = disabled ? Gdiplus::Color(140, 36, 39, 48)
                                : (pressed ? Gdiplus::Color(240, 54, 58, 72) : Gdiplus::Color(210, 38, 41, 50));
                border = Gdiplus::Color(disabled ? 80 : 100, 255, 255, 255);
            }
        } else {
            fill = checked ? (disabled ? Gdiplus::Color(140, 222, 233, 250) : Gdiplus::Color(205, 222, 233, 251))
                           : (disabled ? Gdiplus::Color(120, 251, 250, 247) : Gdiplus::Color(190, 253, 252, 250));
            border = checked ? (disabled ? Gdiplus::Color(110, 120, 150, 210) : Gdiplus::Color(215, 47, 111, 237))
                             : Gdiplus::Color(disabled ? 90 : 160, 255, 255, 255);
        }
        const float glyph = F(state, 14.0f);
        const float glyphX = x + F(state, 10.0f);
        const float glyphY = y + (h - glyph) * 0.5f;
        {
            Gdiplus::Graphics g(dc);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
            FillRoundRect(g, x, y, w, h, radius, fill, &border, F(state, 1.0f));
            DrawCheckGlyph(g, glyphX, glyphY, glyph, checked, disabled);
        }
        textRect.left = static_cast<LONG>(glyphX + glyph + F(state, 7.0f));
        textRect.right -= state.S(6);
        textColor = disabled ? dimText : state.settings.textColor;
        font = state.uiFont;
        textFlags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS;
    } else if (id == IDC_INJECT) {
        const float radius = F(state, 9.0f);
        const Gdiplus::Color fill =
            disabled ? Gdiplus::Color(160, 86, 90, 98)
                     : (pressed ? Gdiplus::Color(240, 72, 76, 84) : Gdiplus::Color(238, 28, 31, 37));
        Gdiplus::Color border = focused && !disabled ? Gdiplus::Color(235, 255, 255, 255)
                                                      : Gdiplus::Color(90, 255, 255, 255);
        {
            Gdiplus::Graphics g(dc);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
            FillRoundRect(g, x, y, w, h, radius, fill, &border, F(state, focused ? 1.5f : 1.0f));
        }
        textColor = disabled ? RGB(228, 228, 228) : RGB(255, 255, 255);
        font = state.boldFont;
    } else {
        const float radius = F(state, 7.0f);
        Gdiplus::Color fill;
        Gdiplus::Color border;
        if (dark) {
            fill = disabled ? Gdiplus::Color(120, 40, 43, 53)
                            : (pressed ? Gdiplus::Color(240, 60, 64, 78) : Gdiplus::Color(215, 42, 45, 56));
            border = focused && !disabled ? Gdiplus::Color(230, 96, 150, 240)
                                          : Gdiplus::Color(disabled ? 60 : 84, 255, 255, 255);
        } else {
            fill = disabled ? Gdiplus::Color(130, 250, 250, 249)
                            : (pressed ? Gdiplus::Color(232, 226, 224, 220) : Gdiplus::Color(208, 253, 252, 250));
            border = focused && !disabled ? Gdiplus::Color(215, 47, 111, 237)
                                          : Gdiplus::Color(disabled ? 95 : 170, 255, 255, 255);
        }
        {
            Gdiplus::Graphics g(dc);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
            FillRoundRect(g, x, y, w, h, radius, fill, &border, F(state, focused ? 1.4f : 1.0f));
        }
        textColor = disabled ? dimText : state.settings.textColor;
    }

    DrawTextLine(dc, ButtonLabel(id), textRect, font, textColor, textFlags);
}

constexpr UINT_PTR kComboCaretTimer = 0x51;
constexpr UINT kCbGetDroppedState = 0x0157;
constexpr size_t kProcessTextLimit = 256;

bool ProcessComboLabel(const GuiState& state, std::wstring& label) {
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

bool ProcessFieldShowsLabel(const GuiState& state) {
    std::wstring label;
    return !state.processText.empty() && ProcessComboLabel(state, label) && label == state.processText;
}

int ProcessFieldTextScroll(const GuiState& state, HDC dc, const std::wstring& text, int caret, int avail) {
    if (avail <= 0) {
        return 0;
    }
    SelectObject(dc, state.uiFont);
    SIZE size{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
    if (size.cx <= avail) {
        return 0;
    }
    const int clamped = std::max(0, std::min(caret, static_cast<int>(text.size())));
    SIZE prefix{};
    GetTextExtentPoint32W(dc, text.c_str(), clamped, &prefix);
    if (prefix.cx <= avail) {
        return 0;
    }
    const int scroll = static_cast<int>(prefix.cx) - avail + state.S(1);
    const int limit = std::max(0, static_cast<int>(size.cx) - avail + state.S(1));
    return std::min(scroll, limit);
}

int ProcessFieldCaretFromX(GuiState& state, HWND hwnd, int x) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int left = static_cast<int>(rc.left) + state.S(11);
    const int avail = static_cast<int>(rc.right) - state.S(30) - left;
    const int length = static_cast<int>(state.processText.size());
    HDC dc = GetDC(hwnd);
    if (dc == nullptr) {
        return length;
    }
    SelectObject(dc, state.uiFont);
    const int scroll = (GetFocus() == hwnd && !state.processAllSelected)
                           ? ProcessFieldTextScroll(state, dc, state.processText, state.processCaret, avail)
                           : 0;
    const int target = x - left + scroll;
    int best = 0;
    int bestDist = -1;
    for (int i = 0; i <= length; ++i) {
        SIZE size{};
        GetTextExtentPoint32W(dc, state.processText.c_str(), i, &size);
        const int dist = size.cx > target ? size.cx - target : target - size.cx;
        if (bestDist < 0 || dist < bestDist) {
            bestDist = dist;
            best = i;
        }
    }
    ReleaseDC(hwnd, dc);
    return best;
}

void RestartProcessCaret(GuiState& state, HWND hwnd) {
    state.processCaretOn = true;
    UINT blink = GetCaretBlinkTime();
    if (blink == 0 || blink == INFINITE) {
        blink = 530;
    }
    SetTimer(hwnd, kComboCaretTimer, blink, nullptr);
}

bool ReadClipboardText(HWND hwnd, std::wstring& out) {
    out.clear();
    if (OpenClipboard(hwnd) == FALSE) {
        return false;
    }
    HANDLE data = GetClipboardData(CF_UNICODETEXT);
    if (data != nullptr) {
        const wchar_t* text = static_cast<const wchar_t*>(GlobalLock(data));
        if (text != nullptr) {
            out = text;
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    return true;
}

std::wstring SanitizeProcessText(const std::wstring& raw) {
    std::wstring result;
    result.reserve(std::min(raw.size(), kProcessTextLimit));
    for (wchar_t ch : raw) {
        if (result.size() >= kProcessTextLimit) {
            break;
        }
        if (ch == L'\r' || ch == L'\n' || ch == L'\t') {
            ch = L' ';
        }
        if (ch < 0x20 || ch == 0x7F) {
            continue;
        }
        result += ch;
    }
    return result;
}

void InsertProcessFieldText(GuiState& state, HWND hwnd, const std::wstring& insert) {
    if (insert.empty()) {
        return;
    }
    if (state.processAllSelected || ProcessFieldShowsLabel(state)) {
        state.processText.clear();
        state.processCaret = 0;
    }
    const int caret = std::max(0, std::min(state.processCaret, static_cast<int>(state.processText.size())));
    const size_t room =
        state.processText.size() < kProcessTextLimit ? kProcessTextLimit - state.processText.size() : 0;
    const std::wstring chunk = insert.substr(0, room);
    state.processText.insert(static_cast<size_t>(caret), chunk);
    state.processCaret = caret + static_cast<int>(chunk.size());
    state.processAllSelected = false;
    if (SendMessageW(hwnd, CB_GETCURSEL, 0, 0) >= 0) {
        SendMessageW(hwnd, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
    }
    InvalidateRect(hwnd, nullptr, FALSE);
    ProcessFieldEdited(state);
}

void ClearProcessField(GuiState& state, HWND hwnd) {
    if (state.processText.empty()) {
        state.processAllSelected = false;
        state.processCaret = 0;
        return;
    }
    state.processText.clear();
    state.processCaret = 0;
    state.processAllSelected = false;
    if (SendMessageW(hwnd, CB_GETCURSEL, 0, 0) >= 0) {
        SendMessageW(hwnd, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
    }
    InvalidateRect(hwnd, nullptr, FALSE);
    ProcessFieldEdited(state);
}

void PaintComboClosed(GuiState& state, HWND hwnd, HDC dc) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) {
        return;
    }
    PaintBackdrop(state, dc, hwnd, rc, true);
    const bool disabled = IsWindowEnabled(hwnd) == FALSE;
    const bool focused = GetFocus() == hwnd;
    const bool processField = hwnd == state.processCombo;
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        const float pad = F(state, 1.0f);
        const float x = static_cast<float>(rc.left) + pad;
        const float y = static_cast<float>(rc.top) + pad;
        const float w = static_cast<float>(rc.right - rc.left) - pad * 2.0f;
        const float h = static_cast<float>(rc.bottom - rc.top) - pad * 2.0f;
        const bool dark = LightText(state);
        Gdiplus::Color fill;
        if (processField) {
            const COLORREF fieldColor = ProcessFieldColor(state);
            fill = Gdiplus::Color(255, GetRValue(fieldColor), GetGValue(fieldColor), GetBValue(fieldColor));
        } else {
            fill = dark ? (disabled ? Gdiplus::Color(150, 30, 33, 42) : Gdiplus::Color(220, 36, 39, 49))
                        : (disabled ? Gdiplus::Color(150, 251, 250, 247) : Gdiplus::Color(215, 253, 253, 252));
        }
        const Gdiplus::Color border =
            focused && !disabled
                ? Gdiplus::Color(dark ? 230 : 215, dark ? 96 : 47, dark ? 150 : 111, dark ? 240 : 237)
                : Gdiplus::Color(disabled ? (dark ? 70 : 90) : (dark ? 95 : 175), 255, 255, 255);
        FillRoundRect(g, x, y, w, h, F(state, 7.0f), fill, &border, F(state, focused ? 1.4f : 1.0f));

        const float cx = static_cast<float>(rc.right) - F(state, 18.0f);
        const float cy = (static_cast<float>(rc.top) + static_cast<float>(rc.bottom)) * 0.5f;
        Gdiplus::Pen pen(dark ? Gdiplus::Color(disabled ? 110 : 230, disabled ? 96 : 200, disabled ? 100 : 204,
                                                disabled ? 112 : 216)
                              : Gdiplus::Color(disabled ? 100 : 220, 58, 62, 72),
                         F(state, 1.6f));
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        pen.SetLineJoin(Gdiplus::LineJoinRound);
        const Gdiplus::PointF points[3] = {
            Gdiplus::PointF(cx - F(state, 4.2f), cy - F(state, 2.0f)),
            Gdiplus::PointF(cx, cy + F(state, 2.3f)),
            Gdiplus::PointF(cx + F(state, 4.2f), cy - F(state, 2.0f)),
        };
        g.DrawLines(&pen, points, 3);
    }
    const COLORREF dim = LightText(state) ? RGB(120, 125, 140) : RGB(108, 112, 120);
    if (processField) {
        const std::wstring& text = state.processText;
        RECT tr{rc.left + state.S(11), rc.top, rc.right - state.S(30), rc.bottom};
        if (tr.right <= tr.left) {
            return;
        }
        const bool dropped = SendMessageW(hwnd, kCbGetDroppedState, 0, 0) != 0;
        const int length = static_cast<int>(text.size());
        const int caret = std::max(0, std::min(state.processCaret, length));
        SelectObject(dc, state.uiFont);
        SIZE full{};
        GetTextExtentPoint32W(dc, text.c_str(), length, &full);
        const int avail = static_cast<int>(tr.right - tr.left);
        const bool showCaret = focused && !disabled && !dropped;
        const int scroll = (showCaret && !state.processAllSelected && !text.empty())
                               ? ProcessFieldTextScroll(state, dc, text, caret, avail)
                               : 0;
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, tr.left, rc.top + state.S(2), tr.right, rc.bottom - state.S(2));
        if (text.empty()) {
            DrawTextLine(dc, L"Type exact .exe name, e.g. RustClient.exe", tr, state.uiFont, dim,
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        } else {
            if (focused && !disabled && state.processAllSelected) {
                const float pad = F(state, 2.0f);
                const float hlW =
                    std::min(static_cast<float>(full.cx) + pad * 2.0f, static_cast<float>(avail));
                const Gdiplus::Color sel =
                    LightText(state) ? Gdiplus::Color(95, 86, 140, 235) : Gdiplus::Color(85, 47, 111, 237);
                Gdiplus::Graphics g(dc);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
                FillRoundRect(g, static_cast<float>(tr.left) - pad, static_cast<float>(rc.top) + F(state, 4.0f), hlW,
                              static_cast<float>(rc.bottom - rc.top) - F(state, 8.0f), F(state, 4.0f), sel, nullptr,
                              0.0f);
            }
            RECT textRect = tr;
            textRect.left -= scroll;
            textRect.right -= scroll;
            DrawTextLine(dc, text, textRect, state.uiFont, disabled ? dim : state.settings.textColor,
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
        if (showCaret && state.processCaretOn && !state.processAllSelected) {
            SIZE prefix{};
            GetTextExtentPoint32W(dc, text.c_str(), caret, &prefix);
            int caretX = static_cast<int>(tr.left) - scroll + static_cast<int>(prefix.cx);
            caretX = std::max(static_cast<int>(tr.left), std::min(caretX, static_cast<int>(tr.right) - 1));
            const int caretW = std::max(1, state.S(1));
            RECT caretRect{caretX, rc.top + state.S(5), caretX + caretW, rc.bottom - state.S(5)};
            HBRUSH brush = CreateSolidBrush(state.settings.textColor);
            FillRect(dc, &caretRect, brush);
            DeleteObject(brush);
        }
        RestoreDC(dc, saved);
        return;
    }
    wchar_t text[256] = {};
    GetWindowTextW(hwnd, text, 256);
    RECT tr{rc.left + state.S(11), rc.top, rc.right - state.S(30), rc.bottom};
    DrawTextLine(dc, text, tr, state.uiFont, disabled ? dim : state.settings.textColor,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

void DrawComboItem(GuiState& state, const DRAWITEMSTRUCT* item) {
    HWND hwnd = item->hwndItem;
    HDC dc = item->hDC;
    const RECT rc = item->rcItem;
    const bool windowDisabled = IsWindowEnabled(hwnd) == FALSE;

    if (item->itemID == static_cast<UINT>(-1)) {
        PaintComboClosed(state, hwnd, dc);
        return;
    }

    const int index = static_cast<int>(item->itemID);
    wchar_t text[512] = {};
    SendMessageW(hwnd, CB_GETLBTEXT, static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(text));
    const bool selected = (item->itemState & ODS_SELECTED) != 0;
    const bool disabled = windowDisabled || (item->itemState & ODS_DISABLED) != 0;
    const bool dark = LightText(state);
    {
        Gdiplus::Graphics g(dc);
        Gdiplus::Color background;
        if (dark) {
            background = selected ? Gdiplus::Color(255, 62, 66, 80) : Gdiplus::Color(255, 32, 35, 43);
        } else {
            background = selected ? Gdiplus::Color(255, 224, 235, 252) : Gdiplus::Color(255, 250, 250, 251);
        }
        Gdiplus::SolidBrush brush(background);
        g.FillRectangle(&brush, static_cast<float>(rc.left), static_cast<float>(rc.top),
                        static_cast<float>(rc.right - rc.left), static_cast<float>(rc.bottom - rc.top));
    }
    RECT tr = rc;
    tr.left += state.S(11);
    tr.right -= state.S(8);
    const COLORREF dim = dark ? RGB(120, 125, 140) : RGB(108, 112, 120);
    DrawTextLine(dc, text, tr, state.uiFont, disabled ? dim : state.settings.textColor,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

void DrawListItem(GuiState& state, const DRAWITEMSTRUCT* item) {
    const int index = static_cast<int>(item->itemID);
    if (index < 0 || index >= static_cast<int>(state.dlls.size())) {
        return;
    }
    const DllItem& dll = state.dlls[static_cast<size_t>(index)];
    HWND hwnd = item->hwndItem;
    HDC dc = item->hDC;
    const RECT rc = item->rcItem;
    PaintBackdrop(state, dc, hwnd, rc, true);

    const bool selected = (item->itemState & ODS_SELECTED) != 0;
    const bool disabled = IsWindowEnabled(hwnd) == FALSE;
    const float chipX = static_cast<float>(rc.left) + F(state, 3.0f);
    const float chipY = static_cast<float>(rc.top) + F(state, 3.0f);
    const float chipW = static_cast<float>(rc.right - rc.left) - F(state, 6.0f);
    const float chipH = static_cast<float>(rc.bottom - rc.top) - F(state, 6.0f);
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        const bool dark = LightText(state);
        const Gdiplus::Color fill =
            dark ? (selected ? Gdiplus::Color(196, 62, 66, 80) : Gdiplus::Color(135, 50, 54, 64))
                 : (selected ? Gdiplus::Color(196, 223, 234, 251) : Gdiplus::Color(135, 255, 255, 255));
        const Gdiplus::Color border =
            dark ? (selected ? Gdiplus::Color(120, 255, 255, 255) : Gdiplus::Color(80, 255, 255, 255))
                 : (selected ? Gdiplus::Color(205, 70, 120, 215) : Gdiplus::Color(110, 255, 255, 255));
        FillRoundRect(g, chipX, chipY, chipW, chipH, F(state, 6.0f), fill, &border, F(state, 1.0f));

        const float glyph = F(state, 14.0f);
        DrawCheckGlyph(g, chipX + F(state, 9.0f), chipY + (chipH - glyph) * 0.5f, glyph, dll.enabled, disabled);

        const bool active = dll.enabled && !disabled;
        Gdiplus::SolidBrush dots(Gdiplus::Color(170, active ? 72 : 146, active ? 76 : 148, active ? 86 : 158));
        const float dotR = F(state, 1.5f);
        const float dotX = chipX + chipW - F(state, 16.0f);
        const float dotY = chipY + chipH * 0.5f;
        for (int i = 0; i < 3; ++i) {
            const float cx = dotX + F(state, static_cast<float>(i) * 4.5f);
            g.FillEllipse(&dots, cx - dotR, dotY - dotR, dotR * 2.0f, dotR * 2.0f);
        }
    }

    RECT tr{rc.left + state.S(30), rc.top, rc.right - state.S(28), rc.bottom};
    const COLORREF dim = LightText(state) ? RGB(120, 125, 140) : RGB(108, 112, 120);
    const COLORREF color = (dll.enabled && !disabled) ? state.settings.textColor : dim;
    DrawTextLine(dc, dll.name, tr, state.uiFont, color,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

LRESULT CALLBACK ListSubclassProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR,
                                  DWORD_PTR refData) {
    GuiState& state = *reinterpret_cast<GuiState*>(refData);
    switch (message) {
        case WM_ERASEBKGND: {
            HDC dc = reinterpret_cast<HDC>(wParam);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            PaintBackdrop(state, dc, hwnd, rc, true);
            return 1;
        }
        case WM_PAINT: {
            if (SendMessageW(hwnd, LB_GETCOUNT, 0, 0) == 0) {
                PAINTSTRUCT ps{};
                HDC dc = BeginPaint(hwnd, &ps);
                RECT rc{};
                GetClientRect(hwnd, &rc);
                PaintBackdrop(state, dc, hwnd, rc, true);
                EndPaint(hwnd, &ps);
                return 0;
            }
            break;
        }
        case WM_LBUTTONDOWN: {
            if (!state.injecting && state.backgroundDc != nullptr) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                const int x = GET_X_LPARAM(lParam);
                const int y = GET_Y_LPARAM(lParam);
                if (x >= rc.right - state.S(34)) {
                    const LRESULT hit = SendMessageW(hwnd, LB_ITEMFROMPOINT, 0, MAKELPARAM(x, y));
                    if (HIWORD(hit) == 0) {
                        const int index = static_cast<int>(LOWORD(hit));
                        if (index >= 0 && index < static_cast<int>(state.dlls.size())) {
                            ReplaceDllAt(state, index);
                            return 0;
                        }
                    }
                }
            }
            break;
        }
        case WM_SETCURSOR: {
            if (LOWORD(lParam) == HTCLIENT) {
                POINT pt{};
                if (GetCursorPos(&pt) && ScreenToClient(hwnd, &pt)) {
                    RECT rc{};
                    GetClientRect(hwnd, &rc);
                    if (pt.x >= rc.right - state.S(34)) {
                        const LRESULT hit = SendMessageW(hwnd, LB_ITEMFROMPOINT, 0, MAKELPARAM(pt.x, pt.y));
                        if (HIWORD(hit) == 0) {
                            const int index = static_cast<int>(LOWORD(hit));
                            if (index >= 0 && index < static_cast<int>(state.dlls.size())) {
                                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                                return TRUE;
                            }
                        }
                    }
                }
            }
            break;
        }
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, ListSubclassProc, 1);
            break;
        default:
            break;
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK ComboSubclassProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR,
                                   DWORD_PTR refData) {
    GuiState& state = *reinterpret_cast<GuiState*>(refData);
    const bool processField = hwnd == state.processCombo && state.processCombo != nullptr;
    const auto editable = [&]() {
        return processField && IsWindowEnabled(hwnd) != FALSE &&
               SendMessageW(hwnd, kCbGetDroppedState, 0, 0) == 0;
    };
    switch (message) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            PaintComboClosed(state, hwnd, dc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_PRINTCLIENT: {
            PaintComboClosed(state, hwnd, reinterpret_cast<HDC>(wParam));
            return 0;
        }
        case WM_GETDLGCODE:
            if (processField && IsWindowEnabled(hwnd) != FALSE) {
                return DefSubclassProc(hwnd, message, wParam, lParam) | DLGC_WANTARROWS | DLGC_WANTCHARS;
            }
            break;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_ENABLE:
        case CB_SETCURSEL:
        case CB_RESETCONTENT:
        case CB_SHOWDROPDOWN: {
            const LRESULT result = DefSubclassProc(hwnd, message, wParam, lParam);
            if (processField) {
                if (message == WM_SETFOCUS) {
                    state.processAllSelected = false;
                    RestartProcessCaret(state, hwnd);
                } else if (message == WM_KILLFOCUS) {
                    KillTimer(hwnd, kComboCaretTimer);
                    state.processCaretOn = true;
                    state.processAllSelected = false;
                } else if (message == WM_ENABLE && wParam == FALSE) {
                    KillTimer(hwnd, kComboCaretTimer);
                    state.processCaretOn = true;
                }
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            UpdateWindow(hwnd);
            return result;
        }
        case WM_TIMER:
            if (processField && wParam == kComboCaretTimer) {
                state.processCaretOn = !state.processCaretOn;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
            if (editable()) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                const int x = GET_X_LPARAM(lParam);
                if (x >= rc.right - state.S(34)) {
                    break;
                }
                SetFocus(hwnd);
                if (ProcessFieldShowsLabel(state)) {
                    state.processAllSelected = true;
                    state.processCaret = static_cast<int>(state.processText.size());
                } else {
                    state.processCaret = ProcessFieldCaretFromX(state, hwnd, x);
                    state.processAllSelected = false;
                }
                RestartProcessCaret(state, hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        case WM_CHAR:
            if (editable()) {
                const wchar_t ch = static_cast<wchar_t>(wParam);
                if (ch >= 0x20 && ch != 0x7F) {
                    InsertProcessFieldText(state, hwnd, std::wstring(1, ch));
                    RestartProcessCaret(state, hwnd);
                }
                return 0;
            }
            break;
        case WM_PASTE:
            if (editable()) {
                std::wstring clip;
                if (ReadClipboardText(hwnd, clip)) {
                    InsertProcessFieldText(state, hwnd, SanitizeProcessText(clip));
                    RestartProcessCaret(state, hwnd);
                }
                return 0;
            }
            break;
        case WM_KEYDOWN:
            if (editable()) {
                const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                const int length = static_cast<int>(state.processText.size());
                const int caret = std::max(0, std::min(state.processCaret, length));
                const auto moveCaret = [&](int next) {
                    state.processCaret = std::max(0, std::min(next, length));
                    state.processAllSelected = false;
                    RestartProcessCaret(state, hwnd);
                    InvalidateRect(hwnd, nullptr, FALSE);
                };
                const auto eraseAt = [&](int index) {
                    state.processAllSelected = false;
                    if (ProcessFieldShowsLabel(state)) {
                        ClearProcessField(state, hwnd);
                        RestartProcessCaret(state, hwnd);
                        return;
                    }
                    state.processText.erase(static_cast<size_t>(index), 1);
                    state.processCaret = index;
                    if (SendMessageW(hwnd, CB_GETCURSEL, 0, 0) >= 0) {
                        SendMessageW(hwnd, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                    ProcessFieldEdited(state);
                    RestartProcessCaret(state, hwnd);
                };
                switch (wParam) {
                    case VK_LEFT:
                        moveCaret(state.processAllSelected ? 0 : caret - 1);
                        return 0;
                    case VK_RIGHT:
                        moveCaret(state.processAllSelected ? length : caret + 1);
                        return 0;
                    case VK_HOME:
                        moveCaret(0);
                        return 0;
                    case VK_END:
                        moveCaret(length);
                        return 0;
                    case VK_BACK:
                        if (state.processAllSelected) {
                            ClearProcessField(state, hwnd);
                        } else if (caret > 0) {
                            eraseAt(caret - 1);
                        }
                        RestartProcessCaret(state, hwnd);
                        return 0;
                    case VK_DELETE:
                        if (state.processAllSelected) {
                            ClearProcessField(state, hwnd);
                        } else if (caret < length) {
                            eraseAt(caret);
                        }
                        RestartProcessCaret(state, hwnd);
                        return 0;
                    case VK_DOWN:
                    case VK_UP:
                    case VK_F4:
                        SendMessageW(hwnd, CB_SHOWDROPDOWN, TRUE, 0);
                        return 0;
                    case VK_RETURN:
                    case VK_ESCAPE:
                        return 0;
                    default:
                        if (ctrl && wParam == 'A') {
                            if (!state.processText.empty()) {
                                state.processAllSelected = true;
                                state.processCaret = length;
                            }
                            RestartProcessCaret(state, hwnd);
                            InvalidateRect(hwnd, nullptr, FALSE);
                            return 0;
                        }
                        if (ctrl && wParam == 'V') {
                            std::wstring clip;
                            if (ReadClipboardText(hwnd, clip)) {
                                InsertProcessFieldText(state, hwnd, SanitizeProcessText(clip));
                                RestartProcessCaret(state, hwnd);
                            }
                            return 0;
                        }
                        break;
                }
            }
            break;
        case WM_NCDESTROY:
            KillTimer(hwnd, kComboCaretTimer);
            RemoveWindowSubclass(hwnd, ComboSubclassProc, 2);
            break;
        default:
            break;
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

}

void AttachListBackdrop(GuiState& state) {
    if (state.dllList != nullptr) {
        SetWindowSubclass(state.dllList, ListSubclassProc, 1, reinterpret_cast<DWORD_PTR>(&state));
    }
    if (state.processCombo != nullptr) {
        SetWindowSubclass(state.processCombo, ComboSubclassProc, 2, reinterpret_cast<DWORD_PTR>(&state));
    }
    if (state.methodCombo != nullptr) {
        SetWindowSubclass(state.methodCombo, ComboSubclassProc, 2, reinterpret_cast<DWORD_PTR>(&state));
    }
}

void DrawOwnedControl(GuiState& state, const DRAWITEMSTRUCT* item) {
    if (item == nullptr) {
        return;
    }
    switch (item->CtlType) {
        case ODT_BUTTON:
            DrawButton(state, item);
            break;
        case ODT_COMBOBOX:
            DrawComboItem(state, item);
            break;
        case ODT_LISTBOX:
            DrawListItem(state, item);
            break;
        default:
            break;
    }
}

void PaintMainWindow(GuiState& state, HDC dc) {
    const int width = state.S(kClientWidth);
    const int height = state.S(kClientHeight);
    if (state.backgroundDc != nullptr) {
        BitBlt(dc, 0, 0, width, height, state.backgroundDc, 0, 0, SRCCOPY);
    } else if (state.whiteBrush != nullptr) {
        RECT all{0, 0, width, height};
        FillRect(dc, &all, state.whiteBrush);
    }

    const bool dark = LightText(state);
    const Gdiplus::Color cardFill = CardFillColor(state);
    const Gdiplus::Color cardBorder(dark ? 60 : 155, 255, 255, 255);
    const float headerX = F(state, 12.0f);
    const float headerY = F(state, 6.0f);
    const float headerW = F(state, 536.0f);
    const float headerH = F(state, 84.0f);
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        const Gdiplus::Color shadow(30, 24, 18, 14);
        FillRoundRect(g, headerX, headerY + F(state, 2.5f), headerW, headerH, F(state, 13.0f), shadow, nullptr, 0.0f);
        FillRoundRect(g, headerX, headerY, headerW, headerH, F(state, 13.0f), cardFill, &cardBorder, F(state, 1.0f));
    }
    const HICON headerIcon = state.processIcon != nullptr ? state.processIcon : state.headerIcon;
    if (headerIcon != nullptr) {
        DrawIconEx(dc, state.S(22), state.S(22), headerIcon, state.S(44), state.S(44), 0, nullptr, DI_NORMAL);
    }
    DrawTextLine(dc, L"Process Name:", RECT{state.S(76), state.S(13), state.S(440), state.S(29)}, state.semiboldFont,
                 state.settings.textColor, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    std::wstring summary = L"No process selected";
    if (state.selectedPid != 0) {
        const wchar_t* arch = ArchName(state.selectedArch);
        const bool builtIn = state.selectedArch == kInjectorArch;
        summary = Format(L"Process ID: 0x%lX (%lu) - %s process, %s", state.selectedPid, state.selectedPid, arch,
                         builtIn ? L"built-in engine" : L"embedded helper");
    }
    DrawTextLine(dc, summary, RECT{state.S(76), state.S(61), state.S(536), state.S(78)}, state.italicFont,
                 dark ? RGB(175, 180, 194) : RGB(76, 78, 88),
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    const float panelX = F(state, 12.0f);
    const float panelY = F(state, 100.0f);
    const float panelW = F(state, 536.0f);
    const float panelH = F(state, 196.0f);
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        const Gdiplus::Color shadow(28, 24, 18, 14);
        FillRoundRect(g, panelX, panelY + F(state, 2.5f), panelW, panelH, F(state, 13.0f), shadow, nullptr, 0.0f);
        FillRoundRect(g, panelX, panelY, panelW, panelH, F(state, 13.0f), cardFill, &cardBorder, F(state, 1.0f));

        Gdiplus::Pen separator(dark ? Gdiplus::Color(40, 255, 255, 255) : Gdiplus::Color(70, 88, 92, 104),
                               F(state, 1.0f));
        g.DrawLine(&separator, F(state, 26.0f), F(state, 130.0f), F(state, 534.0f), F(state, 130.0f));
    }
    DrawTextLine(dc, L"Inject List", RECT{state.S(26), state.S(105), state.S(160), state.S(126)}, state.boldFont,
                 state.settings.textColor, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    DrawTextLine(dc, L"DLL Name", RECT{state.S(170), state.S(109), state.S(360), state.S(125)}, state.semiboldFont,
                 dark ? RGB(175, 180, 194) : RGB(104, 106, 118), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    DrawTextLine(dc, L"Method:", RECT{state.S(14), state.S(308), state.S(62), state.S(324)}, state.semiboldFont,
                 state.settings.textColor, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}
