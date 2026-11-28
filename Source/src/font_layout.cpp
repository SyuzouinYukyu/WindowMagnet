#include "font_layout.hpp"
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <string>

namespace wm {
namespace {
SIZE clientSize(HWND window) {
    RECT client{};
    GetClientRect(window, &client);
    return {client.right, client.bottom};
}

bool windowClass(HWND hwnd, const wchar_t* expected) {
    wchar_t name[48]{};
    return GetClassNameW(hwnd, name, ARRAYSIZE(name)) && _wcsicmp(name, expected) == 0;
}

int scaled(LONG size, double factor) {
    return static_cast<int>(std::lround(static_cast<double>(size) * factor));
}

class WindowDc {
public:
    explicit WindowDc(HWND window) : window_(window), dc(GetDC(window)) {}
    ~WindowDc() { if (dc) ReleaseDC(window_, dc); }
    HWND window_;
    HDC dc;
};
}

FontLayout::~FontLayout() { clear(); }

bool FontLayout::attach(HWND window) {
    window_ = window;
    base_ = clientSize(window);
    WindowDc canvas(window);
    if (!canvas.dc || base_.cx <= 0 || base_.cy <= 0) return false;

    const auto original = reinterpret_cast<HFONT>(SendMessageW(window, WM_GETFONT, 0, 0));
    const auto selected = original ? SelectObject(canvas.dc, original) : nullptr;
    TEXTMETRICW font{};
    const bool measured = GetTextMetricsW(canvas.dc, &font) != FALSE;
    if (selected) SelectObject(canvas.dc, selected);
    if (!measured || font.tmAveCharWidth <= 0 || font.tmHeight <= 0) return false;
    originalWidth_ = static_cast<int>(font.tmAveCharWidth);
    originalHeight_ = static_cast<int>(font.tmHeight);

    SetDialogDpiChangeBehavior(window, DDC_DISABLE_ALL, DDC_DISABLE_ALL);
    constexpr auto flags = static_cast<DIALOG_CONTROL_DPI_CHANGE_BEHAVIORS>(
        DCDC_DISABLE_FONT_UPDATE | DCDC_DISABLE_RELAYOUT);
    for (auto child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        RECT rect{};
        if (!GetWindowRect(child, &rect)) continue;
        MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&rect), 2);
        controls_.push_back({child, rect});
        SetDialogControlDpiChangeBehavior(child, flags, flags);
    }
    return !controls_.empty();
}

bool FontLayout::fit(int points, UINT dpi, const RECT* suggested) {
    if (!window_ || !originalWidth_ || !originalHeight_ || !dpi) return false;
    RECT present{};
    GetWindowRect(window_, &present);
    const RECT preferred = suggested ? *suggested : present;
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromRect(&preferred, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
    HFONT next = font_;
    const bool replace = !next || points_ != points || dpi_ != dpi;
    if (replace) {
        next = CreateFontW(-MulDiv(points, static_cast<int>(dpi), 72), 0, 0, 0, FW_NORMAL,
                           FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        if (!next) return false;
    }
    WindowDc canvas(window_);
    const auto selected = canvas.dc ? SelectObject(canvas.dc, next) : nullptr;
    TEXTMETRICW metrics{};
    if (!selected || !GetTextMetricsW(canvas.dc, &metrics)) {
        if (selected) SelectObject(canvas.dc, selected);
        if (replace) DeleteObject(next);
        return false;
    }

    const int padding = MulDiv(8, static_cast<int>(dpi), 96);
    scaleX_ = static_cast<double>(metrics.tmAveCharWidth) / originalWidth_;
    scaleY_ = static_cast<double>(metrics.tmHeight) / originalHeight_;
    line_ = static_cast<int>(metrics.tmHeight + metrics.tmExternalLeading);
    characterWidth_ = static_cast<int>(metrics.tmAveCharWidth);
    for (const auto& control : controls_) {
        if (!windowClass(control.window, L"Static") && !windowClass(control.window, L"Button")) continue;
        wchar_t label[256]{};
        if (!GetWindowTextW(control.window, label, ARRAYSIZE(label))) continue;
        RECT measured{};
        DrawTextW(canvas.dc, label, -1, &measured, DT_CALCRECT | DT_SINGLELINE);
        const bool button = windowClass(control.window, L"Button");
        const auto buttonStyle = GetWindowLongPtrW(control.window, GWL_STYLE) & BS_TYPEMASK;
        const int extra = (button && buttonStyle == BS_AUTOCHECKBOX ? line_ + padding : 2 * padding);
        const auto width = control.bounds.right - control.bounds.left;
        if (width > 0) scaleX_ = std::max(scaleX_, static_cast<double>(measured.right + extra) / width);
        const auto height = control.bounds.bottom - control.bounds.top;
        if (height > 0 && buttonStyle != BS_GROUPBOX)
            scaleY_ = std::max(scaleY_, static_cast<double>(line_ + (button ? padding / 3 : 0)) / height);
    }
    // Edits, combo boxes and trackbars use font line-height plus control chrome.
    for (const auto& control : controls_) {
        const auto height = control.bounds.bottom - control.bounds.top;
        if (height > 0 && (windowClass(control.window, L"Edit") || windowClass(control.window, L"ComboBox")))
            scaleY_ = std::max(scaleY_, static_cast<double>(line_ + padding) / height);
    }
    SelectObject(canvas.dc, selected);

    if (replace) {
        SendMessageW(window_, WM_SETFONT, reinterpret_cast<WPARAM>(next), FALSE);
        for (const auto& control : controls_) {
            SendMessageW(control.window, WM_SETFONT, reinterpret_cast<WPARAM>(next), FALSE);
            if (windowClass(control.window, L"ComboBox")) {
                SendMessageW(control.window, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), line_ + padding / 2);
                SendMessageW(control.window, CB_SETITEMHEIGHT, 0, line_ + padding / 2);
            }
        }
        if (font_) DeleteObject(font_);
        font_ = next;
        points_ = points;
        dpi_ = dpi;
    }

    content_ = {scaled(base_.cx, scaleX_), scaled(base_.cy, scaleY_)};
    const auto style = static_cast<DWORD>(GetWindowLongPtrW(window_, GWL_STYLE)) & ~(WS_VSCROLL | WS_HSCROLL);
    const auto ex = static_cast<DWORD>(GetWindowLongPtrW(window_, GWL_EXSTYLE));
    RECT chrome{};
    AdjustWindowRectExForDpi(&chrome, style, FALSE, ex, dpi);
    const int borderW = static_cast<int>(chrome.right - chrome.left);
    const int borderH = static_cast<int>(chrome.bottom - chrome.top);
    const int maxW = static_cast<int>(monitor.rcWork.right - monitor.rcWork.left);
    const int maxH = static_cast<int>(monitor.rcWork.bottom - monitor.rcWork.top);
    const int barW = GetSystemMetricsForDpi(SM_CXVSCROLL, dpi);
    const int barH = GetSystemMetricsForDpi(SM_CYHSCROLL, dpi);
    bool horizontal = content_.cx + borderW > maxW;
    const bool vertical = content_.cy + borderH + (horizontal ? barH : 0) > maxH;
    horizontal = horizontal || content_.cx + borderW + (vertical ? barW : 0) > maxW;
    const int width = std::min(maxW, static_cast<int>(content_.cx) + borderW + (vertical ? barW : 0));
    const int height = std::min(maxH, static_cast<int>(content_.cy) + borderH + (horizontal ? barH : 0));
    const auto x = std::clamp(preferred.left, monitor.rcWork.left, monitor.rcWork.right - width);
    const auto y = std::clamp(preferred.top, monitor.rcWork.top, monitor.rcWork.bottom - height);
    ShowScrollBar(window_, SB_HORZ, horizontal);
    ShowScrollBar(window_, SB_VERT, vertical);
    SetWindowPos(window_, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
    viewport_ = clientSize(window_);
    setOffset(offset_.x, offset_.y);
    HWND focus = GetFocus();
    if (focus && IsChild(window_, focus)) reveal(focus);
    return true;
}

void FontLayout::arrange() {
    auto batch = BeginDeferWindowPos(static_cast<int>(controls_.size()));
    for (const auto& control : controls_) {
        const auto& r = control.bounds;
        const auto x = scaled(r.left, scaleX_) - offset_.x;
        const auto y = scaled(r.top, scaleY_) - offset_.y;
        const auto width = scaled(r.right, scaleX_) - scaled(r.left, scaleX_);
        const bool combo = windowClass(control.window, L"ComboBox");
        const auto height = combo ? 6 * (line_ + 3) : scaled(r.bottom, scaleY_) - scaled(r.top, scaleY_);
        constexpr UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW;
        if (batch) batch = DeferWindowPos(batch, control.window, nullptr, x, y, width, height, flags);
        else SetWindowPos(control.window, nullptr, x, y, width, height, flags);
        if (windowClass(control.window, L"ListBox")) {
            const auto count = SendMessageW(control.window, LB_GETCOUNT, 0, 0);
            size_t longest = 0;
            for (LRESULT i = 0; i < count; ++i) {
                const auto n = SendMessageW(control.window, LB_GETTEXTLEN, static_cast<WPARAM>(i), 0);
                if (n > 0) longest = std::max(longest, static_cast<size_t>(n));
            }
            SendMessageW(control.window, LB_SETHORIZONTALEXTENT,
                         static_cast<WPARAM>(longest * static_cast<size_t>(characterWidth_) * 2), 0);
        }
    }
    if (batch) EndDeferWindowPos(batch);
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

void FontLayout::setOffset(int x, int y) {
    offset_ = {std::clamp(x, 0, std::max(0, static_cast<int>(content_.cx - viewport_.cx))),
               std::clamp(y, 0, std::max(0, static_cast<int>(content_.cy - viewport_.cy)))};
    SCROLLINFO horizontal{sizeof(SCROLLINFO), SIF_RANGE | SIF_PAGE | SIF_POS,
        0, static_cast<int>(std::max(0L, content_.cx - 1)), static_cast<UINT>(viewport_.cx), offset_.x, 0};
    SCROLLINFO vertical{sizeof(SCROLLINFO), SIF_RANGE | SIF_PAGE | SIF_POS,
        0, static_cast<int>(std::max(0L, content_.cy - 1)), static_cast<UINT>(viewport_.cy), offset_.y, 0};
    SetScrollInfo(window_, SB_HORZ, &horizontal, TRUE);
    SetScrollInfo(window_, SB_VERT, &vertical, TRUE);
    arrange();
}

void FontLayout::scroll(int bar, unsigned action) {
    SCROLLINFO info{sizeof(SCROLLINFO), SIF_ALL};
    if (!window_ || !GetScrollInfo(window_, bar, &info)) return;
    int position = info.nPos;
    switch (action) {
    case SB_LINEUP: position -= line_; break;
    case SB_LINEDOWN: position += line_; break;
    case SB_PAGEUP: position -= static_cast<int>(info.nPage); break;
    case SB_PAGEDOWN: position += static_cast<int>(info.nPage); break;
    case SB_THUMBPOSITION:
    case SB_THUMBTRACK: position = info.nTrackPos; break;
    case SB_TOP: position = info.nMin; break;
    case SB_BOTTOM: position = info.nMax; break;
    default: return;
    }
    if (bar == SB_HORZ) setOffset(position, offset_.y);
    else setOffset(offset_.x, position);
}

bool FontLayout::wheel(WPARAM value) {
    if (!window_ || content_.cy <= viewport_.cy) return false;
    int delta = GET_WHEEL_DELTA_WPARAM(value);
    if (!delta) return false;
    setOffset(offset_.x, offset_.y - MulDiv(delta, 3 * line_, WHEEL_DELTA));
    return true;
}

void FontLayout::reveal(HWND control) {
    if (!window_ || !control || !IsChild(window_, control)) return;
    RECT rect{};
    GetWindowRect(control, &rect);
    MapWindowPoints(nullptr, window_, reinterpret_cast<POINT*>(&rect), 2);
    if (rect.right <= viewport_.cx && rect.bottom <= viewport_.cy && rect.left >= 0 && rect.top >= 0) return;
    const LONG dx = rect.left < 0 ? rect.left : std::max(0L, rect.right - viewport_.cx);
    const LONG dy = rect.top < 0 ? rect.top : std::max(0L, rect.bottom - viewport_.cy);
    setOffset(offset_.x + dx, offset_.y + dy);
}

void FontLayout::clear() {
    if (font_) DeleteObject(font_);
    font_ = nullptr;
    window_ = nullptr;
    offset_ = {};
    controls_.clear();
}
}
