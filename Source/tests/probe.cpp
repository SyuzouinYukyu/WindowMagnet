#include <windows.h>
#include <cstdio>
#include <cwchar>
#include <cstdlib>

namespace {
constexpr auto title = L"Window Magnet integration fixture";
constexpr UINT reportMessage = WM_APP + 1;
HWND window{}, target{};
HWINEVENTHOOK hooks[3]{};
unsigned starts{}, ends{}, locations{}, applied{}, observed{}, nativeRestores{};
bool active{}, fixture{}, pressed{}, skipped{}, eventFixture{}, eventObserver{};
RECT initial{}, last{};
POINT original{}, expected{};
int step{};

void MouseButton(DWORD flags) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = flags;
    if (SendInput(1, &input, sizeof(input)) != 1) std::printf("sendinput error=%lu\n", GetLastError());
}
void FinishInput() {
    POINT cursor{};
    GetCursorPos(&cursor);
    if (pressed) MouseButton(MOUSEEVENTF_LEFTUP);
    pressed = false;
    if (cursor.x == expected.x && cursor.y == expected.y) SetCursorPos(original.x, original.y);
}
void Drive(HWND hwnd) {
    if (eventObserver) {
        if (!step) {
            target = FindWindowW(nullptr, title);
            if (!target || !GetWindowRect(target, &initial)) { skipped = true; DestroyWindow(hwnd); return; }
        }
        if (step == 0) {
            RECT sample{100, 100, 900, 500};
            MINMAXINFO bounds{};
            DWORD_PTR ignored{};
            const auto a = SendMessageTimeoutW(target, WM_SIZING, WMSZ_RIGHT, reinterpret_cast<LPARAM>(&sample),
                                               SMTO_ABORTIFHUNG | SMTO_BLOCK, 80, &ignored);
            const auto b = SendMessageTimeoutW(target, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&bounds),
                                               SMTO_ABORTIFHUNG | SMTO_BLOCK, 80, &ignored);
            std::printf("sizing_marshaled=%d proposed_right=%ld minmax_marshaled=%d track_width=%ld\n",
                        a != 0, sample.right, b != 0, bounds.ptMaxTrackSize.x);
        }
        if (step <= 11) PostMessageW(target, WM_APP + 2, step, 0);
        else if (step == 14) DestroyWindow(hwnd);
        ++step;
        return;
    }
    if (step == 0) {
        target = FindWindowW(nullptr, title);
        if (!target || GetForegroundWindow() != target || (GetAsyncKeyState(VK_LBUTTON) & 0x8000) ||
            GetSystemMetrics(SM_SWAPBUTTON) || !GetWindowRect(target, &initial) ||
            !GetCursorPos(&original)) {
            std::printf("probe prerequisites target=%p foreground=%p visible=%d swapped=%d\n", static_cast<void*>(target), static_cast<void*>(GetForegroundWindow()), IsWindowVisible(target), GetSystemMetrics(SM_SWAPBUTTON)); skipped = true; DestroyWindow(hwnd); return;
        }
        expected = {initial.left + 140, initial.top + 20};
        if (!SetCursorPos(expected.x, expected.y)) std::printf("cursor error=%lu\n", GetLastError());
        MouseButton(MOUSEEVENTF_LEFTDOWN); pressed = true;
    } else if (step <= 10) {
        POINT cursor{};
        GetCursorPos(&cursor);
        if (std::abs(cursor.x - expected.x) > 12 || std::abs(cursor.y - expected.y) > 12 || GetForegroundWindow() != target) {
            std::printf("step=%d cursor=%ld,%ld expected=%ld,%ld foreground=%p target=%p\n", step,cursor.x,cursor.y,expected.x,expected.y,static_cast<void*>(GetForegroundWindow()),static_cast<void*>(target)); skipped = true; FinishInput(); DestroyWindow(hwnd); return;
        }
        expected.x += 11;
        if (!SetCursorPos(expected.x, expected.y)) std::printf("cursor error=%lu\n", GetLastError());
    } else if (step == 11) {
        FinishInput();
    } else if (step == 14) {
        DestroyWindow(hwnd);
    }
    ++step;
}
LRESULT CALLBACK Procedure(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    constexpr UINT testMessage = WM_APP + 2;
    if (eventFixture && message == WM_SIZING && w == WMSZ_RIGHT) {
        auto& proposed = *reinterpret_cast<RECT*>(l);
        proposed.right = proposed.left + 600;
        return TRUE;
    }
    if (eventFixture && message == WM_GETMINMAXINFO) {
        auto& bounds = *reinterpret_cast<MINMAXINFO*>(l);
        bounds.ptMaxTrackSize.x = 620;
        return 0;
    }
    if (eventFixture && message == testMessage) {
        if (w == 0) NotifyWinEvent(EVENT_SYSTEM_MOVESIZESTART, hwnd, OBJID_WINDOW, CHILDID_SELF);
        else if (w == 11) NotifyWinEvent(EVENT_SYSTEM_MOVESIZEEND, hwnd, OBJID_WINDOW, CHILDID_SELF);
        else SetWindowPos(hwnd, nullptr, 180 + static_cast<int>(w) * 11, 180,
                          0, 0, SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER);
        return 0;
    }
    if (message == WM_DESTROY) { PostQuitMessage(0); return 0; }
    if (message == WM_TIMER) {
        if (w == 1) DestroyWindow(hwnd);
        if (w == 2) Drive(hwnd);
        return 0;
    }
    if (message == reportMessage) {
        auto hwndTarget = reinterpret_cast<HWND>(l);
        RECT rect{};
        if (!active || !GetWindowRect(hwndTarget, &rect)) return 0;
        if (rect.top == initial.top + 7) ++observed;
        if (rect.left != last.left) {
            if (applied && rect.top == initial.top) ++nativeRestores;
            last = rect; std::printf("location x=%ld y=%ld\n", rect.left, rect.top);
            if (SetWindowPos(hwndTarget, nullptr, rect.left, initial.top + 7, 0, 0,
                    SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSIZE | SWP_ASYNCWINDOWPOS)) ++applied;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, message, w, l);
}
void CALLBACK Event(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG object, LONG child, DWORD, DWORD) {
    if (object != OBJID_WINDOW || child != CHILDID_SELF || hwnd != target) return;
    if (event == EVENT_SYSTEM_MOVESIZESTART) { ++starts; active = true; }
    if (event == EVENT_SYSTEM_MOVESIZEEND) { ++ends; active = false; }
    if (event == EVENT_OBJECT_LOCATIONCHANGE && active) {
        ++locations;
        PostMessageW(window, reportMessage, 0, reinterpret_cast<LPARAM>(hwnd));
    }
}
}
int wmain(int argc, wchar_t** argv) {
    eventFixture = argc > 1 && std::wcscmp(argv[1], L"fixture-events") == 0;
    eventObserver = argc > 1 && std::wcscmp(argv[1], L"observe-events") == 0;
    fixture = eventFixture || (argc > 1 && std::wcscmp(argv[1], L"fixture") == 0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = Procedure; wc.hInstance = instance; wc.lpszClassName = L"WmProbe";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    RegisterClassW(&wc);
    window = CreateWindowW(wc.lpszClassName, fixture ? title : L"Window Magnet probe observer",
        WS_OVERLAPPEDWINDOW, 180, 180, 420, 300, nullptr, nullptr, instance, nullptr);
    if (!window) return 2;
    if (fixture) {
        ShowWindow(window, eventFixture ? SW_SHOWNOACTIVATE : SW_SHOWNORMAL);
        ShowWindow(window, eventFixture ? SW_SHOWNA : SW_SHOW);
        if (!eventFixture && !SetForegroundWindow(window)) FlashWindow(window, TRUE);
        SetTimer(window, 1, 5500, nullptr);
    } else {
        const DWORD events[]{EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND, EVENT_OBJECT_LOCATIONCHANGE};
        for (int i = 0; i < 3; ++i) {
            hooks[i] = SetWinEventHook(events[i], events[i], nullptr, Event, 0, 0,
                                       WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
            if (!hooks[i]) return 3;
        }
        SetTimer(window, 2, 100, nullptr);
        SetTimer(window, 1, 3500, nullptr);
    }
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    if (pressed) FinishInput();
    for (auto h : hooks) if (h) UnhookWinEvent(h);
    if (!fixture) {
        std::printf("skipped=%d movesize_start=%u movesize_end=%u location=%u apply_requested=%u observed=%u native_restores=%u\n",
                    skipped, starts, ends, locations, applied, observed, nativeRestores);
        return !skipped && starts && ends && observed ? 0 : 4;
    }
    return 0;
}
