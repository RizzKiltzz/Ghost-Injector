#include "result_dialog.h"

#include <algorithm>
#include <cstring>
#include <objidl.h>

namespace Gdiplus {
using std::max;
using std::min;
}
#include <gdiplus.h>

namespace {

const wchar_t kResultClass[] = L"GhostResultWindow";

const Gdiplus::Color kCardColor(255, 26, 28, 34);
const Gdiplus::Color kSuccessColor(255, 40, 158, 80);
const Gdiplus::Color kFailureColor(255, 214, 64, 64);
const Gdiplus::Color kButtonFill(255, 245, 246, 250);
const Gdiplus::Color kButtonPressed(255, 218, 221, 228);
const Gdiplus::Color kButtonFocus(255, 47, 111, 237);

struct ResultState {
    UINT dpi = 96;
    bool success = true;
    std::wstring heading;
    std::wstring detail;
    HFONT titleFont = nullptr;
    HFONT bodyFont = nullptr;
    HFONT buttonFont = nullptr;
    HBRUSH buttonBrush = nullptr;
    RECT titleRect{};
    RECT detailRect{};
    int width = 0;
    int height = 0;

    int S(int value) const {
        return MulDiv(value, static_cast<int>(dpi), 96);
    }
    float F(float value) const {
        return value * static_cast<float>(dpi) / 96.0f;
    }
};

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

int MeasureWrapped(HDC referenceDc, const std::wstring& text, HFONT font, int width) {
    if (text.empty()) {
        return 0;
    }
    HDC dc = CreateCompatibleDC(referenceDc);
    if (dc == nullptr) {
        return 0;
    }
    HGDIOBJ old = SelectObject(dc, font);
    RECT rc{0, 0, width, 0};
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rc,
              DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
    SelectObject(dc, old);
    DeleteDC(dc);
    return rc.bottom - rc.top;
}

HFONT CreateFont(UINT dpi, int pointSize, int weight, const wchar_t* face) {
    LOGFONTW lf{};
    lf.lfHeight = -MulDiv(pointSize, static_cast<int>(dpi), 72);
    lf.lfWeight = weight;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    wcsncpy_s(lf.lfFaceName, face, _TRUNCATE);
    return CreateFontIndirectW(&lf);
}

void PaintResult(ResultState& state, HDC dc) {
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);

        Gdiplus::SolidBrush background(kCardColor);
        g.FillRectangle(&background, 0.0f, 0.0f, static_cast<float>(state.width), static_cast<float>(state.height));

        const float inset = state.F(1.0f);
        const Gdiplus::Color border(72, 255, 255, 255);
        FillRoundRect(g, inset, inset, static_cast<float>(state.width) - inset * 2.0f,
                      static_cast<float>(state.height) - inset * 2.0f, state.F(11.0f),
                      Gdiplus::Color(0, 0, 0, 0), &border, state.F(1.0f));

        const float iconX = state.F(22.0f);
        const float iconY = state.F(21.0f);
        const float iconD = state.F(34.0f);
        Gdiplus::SolidBrush iconFill(state.success ? kSuccessColor : kFailureColor);
        g.FillEllipse(&iconFill, iconX, iconY, iconD, iconD);

        const float cx = iconX + iconD * 0.5f;
        const float cy = iconY + iconD * 0.5f;
        Gdiplus::Pen glyph(Gdiplus::Color(255, 255, 255, 255), state.F(2.4f));
        glyph.SetStartCap(Gdiplus::LineCapRound);
        glyph.SetEndCap(Gdiplus::LineCapRound);
        glyph.SetLineJoin(Gdiplus::LineJoinRound);
        if (state.success) {
            const Gdiplus::PointF points[3] = {
                Gdiplus::PointF(cx - state.F(7.0f), cy + state.F(0.5f)),
                Gdiplus::PointF(cx - state.F(2.0f), cy + state.F(5.5f)),
                Gdiplus::PointF(cx + state.F(7.0f), cy - state.F(5.0f)),
            };
            g.DrawLines(&glyph, points, 3);
        } else {
            const float arm = state.F(5.5f);
            g.DrawLine(&glyph, cx - arm, cy - arm, cx + arm, cy + arm);
            g.DrawLine(&glyph, cx + arm, cy - arm, cx - arm, cy + arm);
        }
    }

    SetBkMode(dc, TRANSPARENT);
    RECT titleRc = state.titleRect;
    SelectObject(dc, state.titleFont);
    SetTextColor(dc, RGB(247, 248, 250));
    DrawTextW(dc, state.heading.c_str(), static_cast<int>(state.heading.size()), &titleRc,
              DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);

    if (!state.detail.empty()) {
        RECT detailRc = state.detailRect;
        SelectObject(dc, state.bodyFont);
        SetTextColor(dc, RGB(206, 211, 222));
        DrawTextW(dc, state.detail.c_str(), static_cast<int>(state.detail.size()), &detailRc,
                  DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
    }
}

void DrawOkButton(ResultState& state, const DRAWITEMSTRUCT* item) {
    const RECT rc = item->rcItem;
    const bool pressed = (item->itemState & ODS_SELECTED) != 0;
    const bool disabled = (item->itemState & ODS_DISABLED) != 0;
    const bool focused = (item->itemState & ODS_FOCUS) != 0;
    {
        Gdiplus::Graphics g(item->hDC);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        const float pad = state.F(1.0f);
        const float x = static_cast<float>(rc.left) + pad;
        const float y = static_cast<float>(rc.top) + pad;
        const float w = static_cast<float>(rc.right - rc.left) - pad * 2.0f;
        const float h = static_cast<float>(rc.bottom - rc.top) - pad * 2.0f;
        const Gdiplus::Color fill = disabled ? Gdiplus::Color(150, 190, 194, 202)
                                             : (pressed ? kButtonPressed : kButtonFill);
        const Gdiplus::Color border = focused && !disabled ? kButtonFocus : Gdiplus::Color(150, 255, 255, 255);
        FillRoundRect(g, x, y, w, h, state.F(7.0f), fill, &border, state.F(focused ? 1.5f : 1.0f));
    }
    RECT tr = rc;
    SelectObject(item->hDC, state.buttonFont);
    SetBkMode(item->hDC, TRANSPARENT);
    SetTextColor(item->hDC, disabled ? RGB(120, 124, 132) : RGB(24, 26, 31));
    DrawTextW(item->hDC, L"OK", 2, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

LRESULT CALLBACK ResultWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    ResultState* state = reinterpret_cast<ResultState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (state == nullptr) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    switch (message) {
        case WM_ERASEBKGND:
            return 1;
        case WM_CTLCOLORBTN:
            return reinterpret_cast<LRESULT>(state->buttonBrush);
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            PaintResult(*state, dc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DRAWITEM: {
            const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (item != nullptr && item->CtlID == IDOK) {
                DrawOkButton(*state, item);
                return TRUE;
            }
            break;
        }
        case WM_COMMAND:
            if (LOWORD(wParam) == IDOK && HIWORD(wParam) == BN_CLICKED) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        case WM_KEYDOWN:
            if (wParam == VK_RETURN || wParam == VK_ESCAPE) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        case WM_NCHITTEST: {
            const LRESULT hit = DefWindowProcW(hwnd, message, wParam, lParam);
            if (hit == HTCLIENT) {
                return HTCAPTION;
            }
            return hit;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void DestroyResultFonts(ResultState& state) {
    for (HFONT font : {state.titleFont, state.bodyFont, state.buttonFont}) {
        if (font != nullptr) {
            DeleteObject(font);
        }
    }
    state.titleFont = nullptr;
    state.bodyFont = nullptr;
    state.buttonFont = nullptr;
    if (state.buttonBrush != nullptr) {
        DeleteObject(state.buttonBrush);
        state.buttonBrush = nullptr;
    }
}

}

void ShowResultDialog(HWND owner, UINT dpi, bool success, const std::wstring& heading, const std::wstring& detail) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DROPSHADOW | CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = ResultWindowProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kResultClass;
        if (RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            classRegistered = true;
        }
    }
    if (!classRegistered) {
        return;
    }

    ResultState state;
    state.dpi = dpi == 0 ? 96 : dpi;
    state.success = success;
    state.heading = heading;
    state.detail = detail;
    state.titleFont = CreateFont(state.dpi, 11, FW_SEMIBOLD, L"Segoe UI");
    state.bodyFont = CreateFont(state.dpi, 9, FW_NORMAL, L"Segoe UI");
    state.buttonFont = CreateFont(state.dpi, 9, FW_SEMIBOLD, L"Segoe UI");
    state.buttonBrush = CreateSolidBrush(RGB(26, 28, 34));
    if (state.titleFont == nullptr || state.bodyFont == nullptr || state.buttonFont == nullptr ||
        state.buttonBrush == nullptr) {
        DestroyResultFonts(state);
        return;
    }

    const int width = state.S(420);
    const int padX = state.S(22);
    const int iconSize = state.S(34);
    const int textX = padX + iconSize + state.S(14);
    const int textWidth = width - textX - padX;
    const int top = state.S(20);
    const int gapTitleDetail = state.S(4);
    const int gapBody = state.S(18);
    const int buttonWidth = state.S(92);
    const int buttonHeight = state.S(28);
    const int bottom = state.S(18);

    HDC screen = GetDC(nullptr);
    const int titleHeight = std::max(state.S(22), MeasureWrapped(screen, state.heading, state.titleFont, textWidth));
    int detailHeight = state.detail.empty() ? 0 : MeasureWrapped(screen, state.detail, state.bodyFont, textWidth);
    if (screen != nullptr) {
        ReleaseDC(nullptr, screen);
    }
    const int maxDetail = state.S(96);
    if (detailHeight > maxDetail) {
        detailHeight = maxDetail;
    }
    const int height =
        top + titleHeight + (detailHeight > 0 ? gapTitleDetail + detailHeight : 0) + gapBody + buttonHeight + bottom;
    state.width = width;
    state.height = height;
    state.titleRect = RECT{textX, top, textX + textWidth, top + titleHeight};
    state.detailRect = RECT{textX, top + titleHeight + gapTitleDetail, textX + textWidth,
                            top + titleHeight + gapTitleDetail + detailHeight};

    int x = 0;
    int y = 0;
    RECT ownerRect{};
    if (owner != nullptr && GetWindowRect(owner, &ownerRect) != FALSE) {
        x = ownerRect.left + ((ownerRect.right - ownerRect.left) - width) / 2;
        y = ownerRect.top + ((ownerRect.bottom - ownerRect.top) - height) / 2;
    } else {
        x = (GetSystemMetrics(SM_CXSCREEN) - width) / 2;
        y = (GetSystemMetrics(SM_CYSCREEN) - height) / 2;
    }

    const std::wstring windowText = state.detail.empty() ? state.heading : state.heading + L"\n" + state.detail;
    HWND dialog = CreateWindowExW(WS_EX_TOOLWINDOW, kResultClass, windowText.c_str(), WS_POPUP, x, y, width, height,
                                  owner, nullptr, instance, &state);
    if (dialog == nullptr) {
        DestroyResultFonts(state);
        return;
    }
    const int radius = state.S(12);
    HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, radius * 2, radius * 2);
    if (region != nullptr) {
        SetWindowRgn(dialog, region, TRUE);
    }

    const int buttonX = width - padX - buttonWidth;
    const int buttonY = height - bottom - buttonHeight;
    HWND okButton = CreateWindowExW(0, L"BUTTON", L"OK", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP | BS_OWNERDRAW,
                                    buttonX, buttonY, buttonWidth, buttonHeight, dialog,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), instance, nullptr);
    if (okButton != nullptr) {
        SendMessageW(okButton, WM_SETFONT, reinterpret_cast<WPARAM>(state.buttonFont), FALSE);
    }

    if (owner != nullptr) {
        EnableWindow(owner, FALSE);
    }
    ShowWindow(dialog, SW_SHOW);
    UpdateWindow(dialog);
    SetForegroundWindow(dialog);
    if (okButton != nullptr) {
        SetFocus(okButton);
    }

    MSG msg{};
    while (IsWindow(dialog) != FALSE && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (IsWindow(dialog) != FALSE) {
        DestroyWindow(dialog);
    }
    if (owner != nullptr) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    DestroyResultFonts(state);
}
