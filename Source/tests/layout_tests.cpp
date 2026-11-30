#include "font_layout.hpp"
#include "resource.h"
#include <windows.h>
#include <commctrl.h>
#include <algorithm>
#include <cstdio>

namespace {
unsigned good{}, bad{};
void check(const char* name, bool result) {
    if (result) ++good;
    else { ++bad; std::printf("FAIL %s\n", name); }
}
INT_PTR CALLBACK dialogProc(HWND, UINT message, WPARAM, LPARAM) {
    return message == WM_INITDIALOG ? TRUE : FALSE;
}
bool within(RECT inner, RECT outer) {
    return inner.left >= outer.left && inner.top >= outer.top && inner.right <= outer.right && inner.bottom <= outer.bottom;
}
RECT rect(HWND hwnd) {
    RECT result{};
    GetWindowRect(hwnd, &result);
    return result;
}
RECT client(HWND hwnd) {
    RECT client{};
    GetClientRect(hwnd, &client);
    MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&client), 2);
    return client;
}
bool labelsFit(HWND dialog) {
    HDC dc = GetDC(dialog);
    if (!dc) return false;
    const auto font = reinterpret_cast<HFONT>(SendMessageW(dialog, WM_GETFONT, 0, 0));
    const auto selected = font ? SelectObject(dc, font) : nullptr;
    bool fits = selected != nullptr;
    for (auto child = GetWindow(dialog, GW_CHILD); fits && child; child = GetWindow(child, GW_HWNDNEXT)) {
        wchar_t type[32]{}, label[256]{};
        if (!GetClassNameW(child, type, ARRAYSIZE(type)) ||
            (!lstrcmpW(type, L"Static") && !GetWindowTextW(child, label, ARRAYSIZE(label)))) continue;
        if (lstrcmpW(type, L"Static") && lstrcmpW(type, L"Button")) continue;
        if (!GetWindowTextW(child, label, ARRAYSIZE(label))) continue;
        RECT text{};
        DrawTextW(dc, label, -1, &text, DT_CALCRECT | DT_SINGLELINE);
        const auto control = rect(child);
        fits = text.right <= control.right - control.left && text.bottom <= control.bottom - control.top;
    }
    if (selected) SelectObject(dc, selected);
    ReleaseDC(dialog, dc);
    return fits;
}
}

int wmain() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto instance = GetModuleHandleW(nullptr);
    const INITCOMMONCONTROLSEX common{sizeof(common), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    if (!InitCommonControlsEx(&common)) return 2;
    const auto dialog = CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_SETTINGS), nullptr, dialogProc, 0);
    if (!dialog) return 2;
    wm::FontLayout layout;
    check("resource owns stable native controls", layout.attach(dialog));
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(MonitorFromWindow(dialog, MONITOR_DEFAULTTONEAREST), &info)) return 2;
    const auto control = GetDlgItem(dialog, IDC_ATTRACTION);
    const auto initial = rect(control);
    constexpr UINT dpis[]{96, 120, 144, 192};
    for (const auto dpi : dpis) {
        int last = 0;
        bool stages = true;
        bool measured = true;
        for (int points = 9; points <= 14; ++points) {
            stages &= layout.fit(points, dpi);
            const auto r = rect(control);
            const auto height = static_cast<int>(r.bottom - r.top);
            stages &= height >= last && IsWindow(control) && within(rect(dialog), info.rcWork);
            last = height;
            const auto toggle = GetDlgItem(dialog, IDC_DISABLE_REPULSION);
            const auto toggleBounds = rect(toggle);
            measured &= labelsFit(dialog) && IsWindow(toggle) &&
                rect(GetDlgItem(dialog, IDC_REPULSION_SLIDER)).bottom <= toggleBounds.top &&
                rect(GetDlgItem(dialog, IDC_REPULSION)).bottom <= toggleBounds.top &&
                toggleBounds.bottom <= rect(GetDlgItem(dialog, IDC_DISTANCE)).top &&
                SendMessageW(toggle, WM_GETFONT, 0, 0) != 0 &&
                SendMessageW(toggle, WM_GETFONT, 0, 0) ==
                    SendDlgItemMessageW(dialog, IDC_FAST, WM_GETFONT, 0, 0);
        }
        std::printf("simulated_dpi=%u max_edit_height=%d\n", dpi, last);
        check("all points fit work area and retain control identity", stages);
        check("native text measurements fit labels and buttons", measured);
    }
    const UINT largeDpi = static_cast<UINT>(std::max(384L, (info.rcWork.bottom - info.rcWork.top) / 3));
    check("oversized font layout fits the work area", layout.fit(14, largeDpi) && within(rect(dialog), info.rcWork));
    SCROLLINFO vertical{sizeof(SCROLLINFO), SIF_RANGE | SIF_PAGE};
    check("vertical scrolling has usable range", GetScrollInfo(dialog, SB_VERT, &vertical) &&
          vertical.nMax >= static_cast<int>(vertical.nPage));
    const auto bottom = GetDlgItem(dialog, IDCANCEL);
    layout.scroll(SB_VERT, SB_BOTTOM);
    layout.reveal(bottom);
    const auto visible = client(dialog);
    check("lower end can fully reveal the action buttons", within(rect(bottom), visible));
    check("scale returns to normal layout", layout.fit(11, 96) &&
          rect(control).bottom - rect(control).top >= initial.bottom - initial.top);
    DestroyWindow(dialog);
    layout.clear();
    std::printf("layout: pass=%u fail=%u\n", good, bad);
    return bad ? 1 : 0;
}
