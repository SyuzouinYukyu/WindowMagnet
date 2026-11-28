#include <windows.h>
#include <dwmapi.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>

namespace {
HWND moving{}, anchor{};
constexpr wchar_t fixtureClass[] = L"WindowMagnetDragFixture";
POINT saved{}, expected{};
bool pressed{}, restore{}, shifted{}, aspect{}, offset{}, clientHit{}, inMove{};
std::wstring_view mode;
int result = 2;
unsigned started{}, ended{};
UINT dpi{};


LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_DESTROY && hwnd == moving) PostQuitMessage(0);
    if (hwnd == moving) {
        if (message == WM_ENTERSIZEMOVE) inMove = true;
        if (message == WM_EXITSIZEMOVE) inMove = false;
        if (clientHit && inMove && message == WM_NCHITTEST) return HTCLIENT;
        if (offset && message == WM_MOVING) {
            auto& r = *reinterpret_cast<RECT*>(l);
            OffsetRect(&r, 12, 0);
            return TRUE;
        }
    }
    if (aspect && hwnd == moving && message == WM_SIZING && w == WMSZ_RIGHT) {
        auto& r = *reinterpret_cast<RECT*>(l);
        r.bottom = r.top + MulDiv(r.right - r.left, 4, 5);
        return TRUE;
    }
    return DefWindowProcW(hwnd, message, w, l);
}

bool position(HWND hwnd, RECT& rect) {
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect)));
}
bool within(long a, long b, long tolerance = 1) { return std::abs(a - b) <= tolerance; }
bool input(DWORD flags) {
    INPUT event{};
    event.type = INPUT_MOUSE;
    event.mi.dwFlags = flags;
    return SendInput(1, &event, sizeof(event)) == 1;
}
bool shift(bool down) {
    INPUT event{};
    event.type = INPUT_KEYBOARD;
    event.ki.wVk = VK_SHIFT;
    event.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    return SendInput(1, &event, sizeof(event)) == 1;
}
void release() {
    if (shifted) shift(false);
    if (pressed) input(MOUSEEVENTF_LEFTUP);
    shifted = pressed = false;
}
bool placement(long x, long y) {
    POINT current{};
    if (!GetCursorPos(&current) || (restore && (!within(current.x, expected.x, 3) ||
        !within(current.y, expected.y, 3))) || GetForegroundWindow() != moving) return false;
    if (!SetCursorPos(x, y)) return false;
    expected = {x, y};
    restore = true;
    if (mode == L"move" || mode == L"resize" || mode == L"aspect") Sleep(45);
    else {
        constexpr DWORD pauses[]{13, 38, 19, 57, 24, 11};
        Sleep(pauses[static_cast<unsigned>(x + y) % ARRAYSIZE(pauses)]);
    }
    return GetCursorPos(&current) && within(current.x, expected.x, 3) && within(current.y, expected.y, 3) &&
           GetForegroundWindow() == moving;
}
void CALLBACK event(HWINEVENTHOOK, DWORD eventType, HWND hwnd, LONG object, LONG child, DWORD, DWORD) {
    if (object != OBJID_WINDOW || child != CHILDID_SELF || hwnd != moving) return;
    if (eventType == EVENT_SYSTEM_MOVESIZESTART) ++started;
    if (eventType == EVENT_SYSTEM_MOVESIZEEND) ++ended;
}
void verify(bool resize) {
    dpi = GetDpiForWindow(moving);
    RECT initial{}, fixed{}, outer{};
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    const bool prerequisites = GetForegroundWindow() == moving && !GetSystemMetrics(SM_SWAPBUTTON) &&
        !(GetAsyncKeyState(VK_LBUTTON) & 0x8000) && !(GetAsyncKeyState(VK_SHIFT) & 0x8000) &&
        GetCursorPos(&saved) && position(moving, initial) && position(anchor, fixed) &&
        GetWindowRect(moving, &outer) && GetMonitorInfoW(MonitorFromWindow(moving, MONITOR_DEFAULTTONEAREST), &monitor);
    if (!prerequisites) {
        std::puts("drag skipped: fixture desktop, foreground, or mouse is unavailable");
    } else {
        const long gap = fixed.left - initial.right;
        long x = initial.left + 80;
        if (resize) {
            const long middle = (initial.top + initial.bottom) / 2;
            for (x = outer.right - 3; x > initial.right - 8; --x) {
                DWORD_PTR hit{};
                if (SendMessageTimeoutW(moving, WM_NCHITTEST, 0, MAKELPARAM(x, middle),
                                        SMTO_ABORTIFHUNG | SMTO_BLOCK, 50, &hit) && hit == HTRIGHT) break;
            }
        }
        const long y = resize ? (initial.top + initial.bottom) / 2 : initial.top + MulDiv(13, static_cast<int>(dpi), 96);
        if (gap >= 24 && gap <= 80 && placement(x, y) && WindowFromPoint(expected) == moving) {
            DWORD_PTR hit{};
            SendMessageTimeoutW(moving, WM_NCHITTEST, 0, MAKELPARAM(x, y),
                                SMTO_ABORTIFHUNG | SMTO_BLOCK, 50, &hit);
            std::printf("drag_baseline gap=%ld dpi=%u hit=%llu resize=%d\n", gap, dpi,
                        static_cast<unsigned long long>(hit), resize);
            if ((!resize && hit == HTCAPTION) || (resize && hit == HTRIGHT)) {
                pressed = input(MOUSEEVENTF_LEFTDOWN);
                Sleep(75);
                bool moved = pressed;
                const long first = gap - 7 - (offset ? 12 : 0);
                constexpr long steps[]{4, 7, 3, 11, 5, 9};
                unsigned step = 0;
                for (long dx = 4; moved && dx < first;) {
                    moved = placement(x + dx, y);
                    dx += mode == L"move" || mode == L"resize" || mode == L"aspect" ? 4 :
                        steps[step++ % ARRAYSIZE(steps)];
                }
                moved = moved && placement(x + first, y);
                Sleep(100);
                RECT approach{}, released{}, passed{};
                bool heldAtBoundary = false, escaped = false, modifierWorks = false, preserved = false;
                if ((offset || clientHit || mode == L"resize36") && moved) {
                    heldAtBoundary = position(moving, approach) && within(approach.right, fixed.left);
                    preserved = resize ? approach.left == initial.left && approach.top == initial.top &&
                        approach.bottom == initial.bottom :
                        approach.right - approach.left == initial.right - initial.left &&
                        approach.bottom - approach.top == initial.bottom - initial.top;
                } else if (resize && moved) {
                    if (position(moving, approach)) {
                        heldAtBoundary = within(approach.right, fixed.left);
                        if (aspect) {
                            RECT current{};
                            preserved = GetWindowRect(moving, &current) &&
                                current.left == outer.left && current.top == outer.top &&
                                current.bottom - current.top == MulDiv(current.right - current.left, 4, 5) &&
                                within(approach.right, fixed.left - 7, 2);
                        } else {
                            preserved = approach.left == initial.left && approach.top == initial.top &&
                                        approach.bottom == initial.bottom;
                        }
                    }
                } else if (moved && position(moving, approach)) {
                    heldAtBoundary = within(approach.right, fixed.left);
                    preserved = approach.right - approach.left == initial.right - initial.left &&
                                approach.bottom - approach.top == initial.bottom - initial.top;
                    shifted = shift(true);
                    Sleep(105);
                    if (shifted && position(moving, released)) {
                        modifierWorks = within(released.right, fixed.left - 7, 2);
                        shift(false);
                        shifted = false;
                    }
                    moved = placement(x + gap - 4, y) && placement(x + gap + 1, y) &&
                            position(moving, released) && placement(x + gap + 7, y) && position(moving, passed);
                    escaped = moved && within(released.right, fixed.left) && within(passed.right, fixed.left + 7, 2);
                }
                std::printf("drag_result gap_at_approach=%ld aligned=%d preserved=%d modifier=%d resistance_and_pass=%d "
                            "held_gap=%ld passed_gap=%ld\n", fixed.left - approach.right, heldAtBoundary,
                            preserved, modifierWorks, escaped, resize ? 0 : fixed.left - released.right, resize ? 0 : fixed.left - passed.right);
                result = moved && (aspect ? !heldAtBoundary : heldAtBoundary) && preserved && (resize || ((offset || clientHit || (escaped && modifierWorks)))) ? 0 : 1;
            }
        }
    }
    release();
    POINT cursor{};
    if (restore && GetCursorPos(&cursor) && within(cursor.x, expected.x, 2) && within(cursor.y, expected.y, 2))
        SetCursorPos(saved.x, saved.y);
    Sleep(120);
    PostMessageW(moving, WM_CLOSE, 0, 0);
}

struct Launch {
    PROCESS_INFORMATION process{};
    ~Launch() {
        if (process.hProcess) {
            EnumWindows([](HWND hwnd, LPARAM parameter) -> BOOL {
                const auto args = reinterpret_cast<Launch*>(parameter);
                DWORD pid{};
                GetWindowThreadProcessId(hwnd, &pid);
                if (pid == args->process.dwProcessId) {
                    wchar_t name[128]{};
                    GetClassNameW(hwnd, name, ARRAYSIZE(name));
                    if (std::wstring_view(name).starts_with(L"WindowMagnet.Tray.")) PostMessageW(hwnd, WM_CLOSE, 0, 0);
                }
                return TRUE;
            }, reinterpret_cast<LPARAM>(this));
            if (WaitForSingleObject(process.hProcess, 2600) == WAIT_TIMEOUT)
                std::puts("test process did not exit after WM_CLOSE");
            CloseHandle(process.hProcess);
        }
        if (process.hThread) CloseHandle(process.hThread);
    }
    bool start(const std::filesystem::path& path) {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        auto command = L"\"" + path.wstring() + L"\"";
        return CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                              nullptr, nullptr, &startup, &process) != FALSE && WaitForInputIdle(process.hProcess, 3000) == 0;
    }
};
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) { std::puts("Usage: wm_drag_tests.exe <test-build.exe> move|resize|aspect|resize36|offset|client"); return 2; }
    mode = argv[2];
    aspect = mode == L"aspect";
    offset = mode == L"offset";
    clientHit = mode == L"client";
    const bool resize = aspect || mode == L"resize" || mode == L"resize36";
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Launch app;
    if (!app.start(std::filesystem::absolute(argv[1]))) return 2;
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.lpfnWndProc = windowProc;
    cls.hInstance = instance;
    cls.lpszClassName = fixtureClass;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    if (!RegisterClassW(&cls)) return 2;
    POINT pointer{};
    GetCursorPos(&pointer);
    MONITORINFO work{};
    work.cbSize = sizeof(work);
    if (!GetMonitorInfoW(MonitorFromPoint(pointer, MONITOR_DEFAULTTOPRIMARY), &work) ||
        work.rcWork.right - work.rcWork.left < 760 || work.rcWork.bottom - work.rcWork.top < 380) return 2;
    const auto x = work.rcWork.left + 85, y = work.rcWork.top + 85;
    anchor = CreateWindowW(fixtureClass, L"Window Magnet Test — Anchor", WS_OVERLAPPEDWINDOW,
                           x + (offset ? 357 : 325), y, 265, 230, nullptr, nullptr, instance, nullptr);
    moving = CreateWindowW(fixtureClass, L"Window Magnet Test — Drag", WS_OVERLAPPEDWINDOW,
                           x, y, 300, 240, nullptr, nullptr, instance, nullptr);
    if (!anchor || !moving) return 2;
    ShowWindow(anchor, SW_SHOWNA);
    ShowWindow(moving, SW_SHOW);
    SetForegroundWindow(moving);
    const auto hook = SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND, nullptr,
                                     event, GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT);
    std::thread driver([resize] { Sleep(250); verify(resize); });
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    driver.join();
    if (hook) UnhookWinEvent(hook);
    DestroyWindow(anchor);
    std::printf("native_drag_events start=%u end=%u\n", started, ended);
    return result || !started || !ended ? (result ? result : 1) : 0;
}
