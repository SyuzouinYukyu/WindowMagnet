#include <windows.h>
#include <dwmapi.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>

namespace {
HWND moving{}, anchor{};
HWND magnetTray{};
constexpr wchar_t fixtureClass[] = L"WindowMagnetDragFixture";
POINT saved{}, expected{};
bool pressed{}, restore{}, shifted{}, aspect{}, offset{}, clientHit{}, inMove{}, releaseTest{}, corner{};
bool trace{};
std::atomic_bool stallNext{}, stalled{};
std::atomic_bool stallPlacement{}, placementStalled{}, keepAtEnd{}, independentDone{};
std::atomic_uint lateCorrections{}, commits{};
std::atomic<ULONGLONG> nativeEnd{}, commitTime{};
RECT nativeFinal{}, keepRect{};
std::wstring_view mode;
int result = 2;
unsigned started{}, ended{};
UINT dpi{};


LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_DESTROY && hwnd == moving) PostQuitMessage(0);
    if (hwnd == moving) {
        if (message == WM_ENTERSIZEMOVE) inMove = true;
        if (message == WM_EXITSIZEMOVE) {
            inMove = false;
            GetWindowRect(hwnd, &nativeFinal);
            nativeEnd = GetTickCount64();
            if (mode == L"release-external") {
                SetWindowPos(hwnd, nullptr, nativeFinal.left - 23, nativeFinal.top, 0, 0,
                             SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER);
                independentDone = true;
            }
            if (mode == L"release-destroy") {
                DestroyWindow(hwnd);
                return 0;
            }
        }
        if (trace && message == WM_EXITSIZEMOVE) {
            std::printf("trace t=%llu WM_EXITSIZEMOVE\n", GetTickCount64());
        }
        if (trace && inMove && (message == WM_MOVING || message == WM_SIZING)) {
            const auto& rect = *reinterpret_cast<const RECT*>(l);
            std::printf("trace t=%llu %s left=%ld right=%ld\n", GetTickCount64(),
                message == WM_MOVING ? "WM_MOVING" : "WM_SIZING", rect.left, rect.right);
        }
        if (message == WM_WINDOWPOSCHANGING) {
            const auto& position = *reinterpret_cast<const WINDOWPOS*>(l);
            const bool down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            const auto app = SWP_DEFERERASE | SWP_NOOWNERZORDER;
            const bool correction = (position.flags & app) == app;
            if (correction && !down && !inMove && !(position.flags & SWP_ASYNCWINDOWPOS)) ++commits;
            if (trace) std::printf("trace t=%llu WINDOWPOS x=%d cx=%d flags=0x%x down=%d in_loop=%d\n",
                GetTickCount64(), position.x, position.cx, position.flags, down, inMove);
            if (correction && (stallPlacement.exchange(false) ||
                (!down && !inMove && mode == L"release-final-stall"))) {
                placementStalled = true;
                Sleep(375);
            }
        }
        if (message == WM_WINDOWPOSCHANGED) {
            const auto& placement = *reinterpret_cast<const WINDOWPOS*>(l);
            const auto app = SWP_DEFERERASE | SWP_NOOWNERZORDER;
            if ((placement.flags & app) == app && !(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
                if (inMove || (placement.flags & SWP_ASYNCWINDOWPOS)) ++lateCorrections;
                else if (commits && !commitTime) commitTime = GetTickCount64();
            }
        }
        if (message == WM_MOVING && keepAtEnd && !(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
            *reinterpret_cast<RECT*>(l) = keepRect;
            return TRUE;
        }
        if (clientHit && inMove && message == WM_NCHITTEST) return HTCLIENT;
        if (offset && message == WM_MOVING) {
            auto& r = *reinterpret_cast<RECT*>(l);
            OffsetRect(&r, 12, 0);
            return TRUE;
        }
        if (inMove && message == WM_WINDOWPOSCHANGED && stallNext.exchange(false)) {
            const auto nativeResult = DefWindowProcW(hwnd, message, w, l);
            stalled = true;
            Sleep(150);
            return nativeResult;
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
bool key(WORD virtualKey, bool down) {
    INPUT event{};
    event.type = INPUT_KEYBOARD;
    event.ki.wVk = virtualKey;
    event.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    return SendInput(1, &event, sizeof(event)) == 1;
}
bool shift(bool down) { return key(VK_SHIFT, down); }
bool upAndDown() {
    INPUT actions[2]{};
    actions[0].type = actions[1].type = INPUT_MOUSE;
    actions[0].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    actions[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    const auto sent = SendInput(ARRAYSIZE(actions), actions, sizeof(INPUT));
    if (sent == 1) pressed = false;
    return sent == ARRAYSIZE(actions);
}
void release() {
    if (shifted) shift(false);
    if (pressed) {
        if (trace) std::printf("trace t=%llu send primary-up\n", GetTickCount64());
        input(MOUSEEVENTF_LEFTUP);
    }
    shifted = pressed = false;
}
bool placement(long x, long y, bool pause = true) {
    POINT current{};
    if (!GetCursorPos(&current) || (restore && (!within(current.x, expected.x, 3) ||
        !within(current.y, expected.y, 3))) || GetForegroundWindow() != moving) return false;
    if (!SetCursorPos(x, y)) {
        std::printf("SetCursorPos failed error=%lu\n", GetLastError());
        return false;
    }
    expected = {x, y};
    restore = true;
    if (pause && (releaseTest || mode == L"move" || mode == L"resize" || mode == L"aspect")) Sleep(45);
    else if (pause) {
        constexpr DWORD pauses[]{13, 38, 19, 57, 24, 11};
        Sleep(pauses[static_cast<unsigned>(x + y) % ARRAYSIZE(pauses)]);
    }
    if (GetCursorPos(&current) && within(current.x, expected.x, 3) && within(current.y, expected.y, 3) &&
        GetForegroundWindow() == moving) return true;
    std::printf("fixture lost input position actual=%ld,%ld expected=%ld,%ld foreground_matches=%d\n",
                current.x, current.y, expected.x, expected.y, GetForegroundWindow() == moving);
    return false;
}

bool beginInput(long x, long y) {
    if (!placement(x, y) || WindowFromPoint(expected) != moving || !input(MOUSEEVENTF_LEFTDOWN)) return false;
    pressed = true;
    Sleep(75);
    return true;
}

bool activateFixture() {
    if (GetForegroundWindow() == moving) return true;
    RECT bounds{};
    if (!position(moving, bounds) || !GetCursorPos(&saved) ||
        !SetWindowPos(moving, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE)) return false;
    expected = {bounds.left + 80, bounds.top + 80};
    const bool eligible = WindowFromPoint(expected) == moving &&
        SetCursorPos(expected.x, expected.y);
    restore = eligible;
    if (eligible && input(MOUSEEVENTF_LEFTDOWN)) {
        pressed = true;
        release();
        Sleep(110);
    }
    SetWindowPos(moving, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
    return GetForegroundWindow() == moving;
}

bool watchRelease(RECT heldRect, RECT fixed, DWORD timeout = 1050,
                  bool allowCommit = false, RECT expectedNative = {}, unsigned initialCommits = 0) {
    bool stable = true, departed = false, returned = false;
    int maxChange = 0;
    RECT last{};
    const auto start = GetTickCount64();
    ULONGLONG observedJump{}, observedReturn{};
    do {
        if (!position(moving, last)) return false;
        const auto difference = std::max({std::abs(last.left - heldRect.left),
            std::abs(last.top - heldRect.top), std::abs(last.right - heldRect.right),
            std::abs(last.bottom - heldRect.bottom)});
        maxChange = std::max(maxChange, static_cast<int>(difference));
        if (difference) {
            if (!departed) observedJump = GetTickCount64();
            departed = true;
            if (!allowCommit || returned) stable = false;
        } else if (departed && !returned) {
            returned = true;
            observedReturn = GetTickCount64();
        }
        Sleep(10);
    } while (GetTickCount64() - start < timeout);
    RECT anchorNow{};
    const bool fixedAnchor = position(anchor, anchorNow) && EqualRect(&fixed, &anchorNow);
    std::printf("release_gap_before=%ld after=%ld max_rect_change=%d stable=%d anchor_unchanged=%d\n",
                fixed.left - heldRect.right, fixed.left - last.right, maxChange, stable, fixedAnchor);
    if (allowCommit) {
        const auto exit = nativeEnd.load();
        const auto applied = commitTime.load();
        if (!exit) return false;
        const bool overwritten = !EqualRect(&expectedNative, &nativeFinal);
        RECT finalNative{};
        if (!GetWindowRect(moving, &finalNative)) return false;
        std::printf("commit_count=%u native_overwrite=%d elapsed_ms=%llu sampled_jump_ms=%llu "
                    "held_native=(%ld,%ld,%ld,%ld) native_final=(%ld,%ld,%ld,%ld) final=(%ld,%ld,%ld,%ld)\n",
                    commits.load() - initialCommits, overwritten, applied ? applied - exit : 0,
                    observedReturn ? observedReturn - observedJump : 0,
                    expectedNative.left, expectedNative.top, expectedNative.right, expectedNative.bottom,
                    nativeFinal.left, nativeFinal.top, nativeFinal.right, nativeFinal.bottom,
                    finalNative.left, finalNative.top, finalNative.right, finalNative.bottom);
        stable &= EqualRect(&expectedNative, &finalNative) &&
            (overwritten ? commits == initialCommits + 1 && applied >= exit && applied - exit <= 100 :
                commits == initialCommits);
    } else {
        stable &= commits == initialCommits;
    }
    return stable && fixedAnchor && EqualRect(&heldRect, &last);
}

bool verifyRelease(long x, long y, RECT initial, RECT fixed, RECT original) {
    const long gap = fixed.left - initial.right;
    const bool fast = mode == L"release-fast";
    const bool repulsionOnly = mode == L"release-repel";
    const bool delay = mode == L"release-delay";
    const bool noSnap = mode == L"release-free" || mode == L"release-excluded" || fast || delay;
    const bool escape = mode == L"release-esc";
    const bool windowsSnap = mode == L"release-windows";
    const bool repeat = mode == L"release-repeat";
    const bool unlock = mode == L"release-unlocked";
    const bool dragStall = mode == L"release-drag-stall";
    const bool finalStall = mode == L"release-final-stall";
    const bool destroy = mode == L"release-destroy";
    const bool external = mode == L"release-external";
    const bool repress = mode == L"release-repress";
    if (!beginInput(x, y)) return false;
    if (windowsSnap) {
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        RECT clip{};
        if (!GetMonitorInfoW(MonitorFromWindow(moving, MONITOR_DEFAULTTONEAREST), &monitor) ||
            !GetClipCursor(&clip)) return false;
        if (!placement(x + 15, std::max(monitor.rcMonitor.top, clip.top))) {
            POINT clipped{};
            if (GetForegroundWindow() != moving || !GetCursorPos(&clipped) ||
                !within(clipped.x, x + 15) || clipped.y > monitor.rcWork.top + 64) return false;
            expected = clipped;
        }
        Sleep(500);
        release();
        Sleep(350);
        std::printf("windows_snap_maximized=%d\n", IsZoomed(moving) != FALSE);
        return IsZoomed(moving) != FALSE;
    }

    const long approach = repulsionOnly ? gap - 3 : (noSnap || dragStall) ? gap - 27 : gap - 15;
    for (long step = 4; step <= approach; step += 4) {
        if (!placement(x + step, y + (corner ? step / 2 : 0))) return false;
    }
    const long end = repulsionOnly ? gap + 2 : gap - 7;
    if (delay) stallNext = true;
    if (dragStall) stallPlacement = true;
    if (mode == L"release-free") {
        if (!placement(x + gap - 27, y)) return false;
    } else if (!placement(x + end, y + (corner ? end / 2 : 0), !fast)) return false;

    if (dragStall) {
        const auto until = GetTickCount64() + 125;
        while (!placementStalled && GetTickCount64() < until) Sleep(5);
        if (!placementStalled) return false;
        release();
        DWORD_PTR reply{};
        const bool responsive = SendMessageTimeoutW(magnetTray, WM_NULL, 0, 0,
            SMTO_ABORTIFHUNG | SMTO_BLOCK, 60, &reply) != 0;
        Sleep(1050);
        std::printf("inflight_drag_responsive=%d late_drag_writes=%u commits=%u\n",
                    responsive, lateCorrections.load(), commits.load());
        return responsive && !lateCorrections && !commits;
    }
    if (unlock && !placement(x + gap + 30, y)) return false;
    if (fast) release();
    if (delay) {
        const auto until = GetTickCount64() + 100;
        while (!stalled && GetTickCount64() < until) Sleep(5);
        if (!stalled) return false;
        Sleep(45);
    }
    if (!delay && !fast) Sleep(120);
    RECT heldRect{};
    if (!position(moving, heldRect)) return false;
    const bool aligned = within(heldRect.right, fixed.left);
    std::printf("aligned=%d expected=%d actual_gap=%ld\n", aligned, !noSnap, fixed.left - heldRect.right);
    const bool preserved = (!corner && mode != L"release-resize") ||
        (heldRect.left == initial.left && heldRect.top == initial.top &&
            (corner ? heldRect.bottom != initial.bottom : heldRect.bottom == initial.bottom));
    if (!delay && !fast && !watchRelease(heldRect, fixed, 120)) return false;
    if (escape && (!key(VK_ESCAPE, true) || !key(VK_ESCAPE, false))) return false;
    if (escape) Sleep(130);
    RECT heldNative{};
    if (!GetWindowRect(moving, &heldNative)) return false;
    if (mode == L"release-settled") {
        keepRect = heldNative;
        keepAtEnd = true;
    }
    if (repress) {
        if (!upAndDown()) return false;
        Sleep(105);
        release();
        Sleep(1050);
        std::printf("rapid_repress_commits=%u late_drag_writes=%u\n", commits.load(), lateCorrections.load());
        return !commits && !lateCorrections;
    }
    if (!fast) release();
    if (finalStall) {
        const auto until = GetTickCount64() + 150;
        while (!placementStalled && GetTickCount64() < until) Sleep(5);
        if (!placementStalled) return false;
        DWORD_PTR reply{};
        const bool responsive = SendMessageTimeoutW(magnetTray, WM_NULL, 0, 0,
            SMTO_ABORTIFHUNG | SMTO_BLOCK, 60, &reply) != 0;
        std::printf("inflight_final_responsive=%d\n", responsive);
        if (!responsive) return false;
    }
    if (destroy) {
        Sleep(1050);
        std::printf("destroyed=%d commits=%u\n", !IsWindow(moving), commits.load());
        return !IsWindow(moving) && !commits && !lateCorrections;
    }
    if (external) {
        const auto until = GetTickCount64() + 125;
        while (!independentDone && GetTickCount64() < until) Sleep(5);
        RECT independent{};
        if (!independentDone || !GetWindowRect(moving, &independent) ||
            independent.left != nativeFinal.left - 23 || !position(moving, heldRect)) return false;
    }
    if (escape) {
        RECT restored{};
        if (!GetWindowRect(moving, &restored) || !EqualRect(&original, &restored) ||
            !position(moving, heldRect)) return false;
    }
    if (fast) {
        Sleep(50);
        if (!position(moving, heldRect)) return false;
    }
    const bool stable = watchRelease(heldRect, fixed, 1050, !noSnap && !escape && !unlock && !external, heldNative);
    if (repeat) {
        const long nextX = heldRect.left + 80;
        if (!beginInput(nextX, y) || !placement(nextX - 22, y) || !placement(nextX - 42, y)) return false;
        RECT next{};
        if (!position(moving, next) || next.left >= heldRect.left) return false;
        const auto priorCommits = commits.load();
        release();
        if (!watchRelease(next, fixed, 1050, false, {}, priorCommits)) return false;
    }
    if (lateCorrections) std::printf("drag_corrections_after_up=%u\n", lateCorrections.load());
    return stable && preserved && aligned == !(noSnap || unlock) && !lateCorrections;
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
    const bool prerequisites = !GetSystemMetrics(SM_SWAPBUTTON) &&
        !(GetAsyncKeyState(VK_LBUTTON) & 0x8000) && !(GetAsyncKeyState(VK_SHIFT) & 0x8000) &&
        GetCursorPos(&saved) && activateFixture() && position(moving, initial) && position(anchor, fixed) &&
        GetWindowRect(moving, &outer) && GetMonitorInfoW(MonitorFromWindow(moving, MONITOR_DEFAULTTONEAREST), &monitor);
    if (!prerequisites) {
        std::puts("drag skipped: fixture desktop, foreground, or mouse is unavailable");
    } else {
        const long gap = fixed.left - initial.right;
        long x = initial.left + 80;
        if (resize) {
            const long middle = corner ? outer.bottom - 3 : (initial.top + initial.bottom) / 2;
            const auto edge = corner ? HTBOTTOMRIGHT : HTRIGHT;
            for (x = outer.right - 3; x > initial.right - 8; --x) {
                DWORD_PTR hit{};
                if (SendMessageTimeoutW(moving, WM_NCHITTEST, 0, MAKELPARAM(x, middle),
                                        SMTO_ABORTIFHUNG | SMTO_BLOCK, 50, &hit) &&
                    hit == static_cast<DWORD_PTR>(edge)) break;
            }
        }
        const long y = corner ? outer.bottom - 3 : resize ? (initial.top + initial.bottom) / 2 :
            initial.top + MulDiv(13, static_cast<int>(dpi), 96);
        std::printf("fixture gap=%ld dpi=%u start=%ld,%ld\n", gap, dpi, x, y);
        if (gap >= 24 && gap <= 80 && placement(x, y) && WindowFromPoint(expected) == moving) {
            DWORD_PTR hit{};
            SendMessageTimeoutW(moving, WM_NCHITTEST, 0, MAKELPARAM(x, y),
                                SMTO_ABORTIFHUNG | SMTO_BLOCK, 50, &hit);
            std::printf("drag_baseline gap=%ld dpi=%u hit=%llu resize=%d\n", gap, dpi,
                        static_cast<unsigned long long>(hit), resize);
            if (releaseTest && hit == static_cast<DWORD_PTR>(corner ? HTBOTTOMRIGHT : resize ? HTRIGHT : HTCAPTION)) {
                result = verifyRelease(x, y, initial, fixed, outer) ? 0 : 1;
            } else if ((!resize && hit == HTCAPTION) || (resize && hit == HTRIGHT)) {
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
    struct TraySearch {
        DWORD pid{};
        HWND hwnd{};
    };
    static HWND tray(DWORD pid) {
        TraySearch search{pid};
        EnumWindows([](HWND hwnd, LPARAM parameter) -> BOOL {
            auto& match = *reinterpret_cast<TraySearch*>(parameter);
            DWORD actual{};
            GetWindowThreadProcessId(hwnd, &actual);
            if (match.pid && actual != match.pid) return TRUE;
            wchar_t name[128]{};
            if (!GetClassNameW(hwnd, name, ARRAYSIZE(name)) ||
                !std::wstring_view(name).starts_with(L"WindowMagnet.Tray.")) return TRUE;
            match.hwnd = hwnd;
            return FALSE;
        }, reinterpret_cast<LPARAM>(&search));
        return search.hwnd;
    }
    ~Launch() {
        if (process.hProcess) {
            if (const auto hwnd = tray(process.dwProcessId)) PostMessageW(hwnd, WM_CLOSE, 0, 0);
            if (WaitForSingleObject(process.hProcess, 2600) == WAIT_TIMEOUT)
                std::puts("test process did not exit after WM_CLOSE");
            CloseHandle(process.hProcess);
        }
        if (process.hThread) CloseHandle(process.hThread);
    }
    bool start(const std::filesystem::path& path) {
        if (tray(0)) {
            std::puts("drag skipped: a Window Magnet instance is already running");
            return false;
        }
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        auto command = L"\"" + path.wstring() + L"\"";
        if (!CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                            nullptr, nullptr, &startup, &process) ||
            WaitForInputIdle(process.hProcess, 3000) != 0) return false;
        for (int i = 0; i < 60 && WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT; ++i) {
            if (tray(process.dwProcessId)) {
                std::printf("isolated_tray_pid=%lu\n", process.dwProcessId);
                return true;
            }
            Sleep(25);
        }
        std::puts("drag skipped: isolated process did not create its own tray");
        return false;
    }
};
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) {
        std::puts("Usage: wm_drag_tests.exe <test-build.exe> move|resize|aspect|resize36|offset|client|"
                  "release-move|release-fast|release-repel|release-resize|release-corner|release-free|"
                  "release-delay|release-repeat|release-esc|release-windows|release-excluded|"
                  "release-settled|release-external|release-destroy|release-unlocked|release-repress|"
                  "release-drag-stall|release-final-stall");
        return 2;
    }
    mode = argv[2];
    wchar_t traceValue[2]{};
    trace = GetEnvironmentVariableW(L"WINDOW_MAGNET_DRAG_TRACE", traceValue, ARRAYSIZE(traceValue)) != 0;
    aspect = mode == L"aspect";
    offset = mode == L"offset";
    clientHit = mode == L"client";
    releaseTest = mode.starts_with(L"release-");
    corner = mode == L"release-corner";
    const bool resize = aspect || mode == L"resize" || mode == L"resize36" || mode == L"release-resize" || corner;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Launch app;
    if (std::wstring_view(argv[1]) == L"-" && mode == L"release-windows") {
        if (Launch::tray(0)) return 2;
    } else {
        if (!app.start(std::filesystem::absolute(argv[1]))) return 2;
        magnetTray = Launch::tray(app.process.dwProcessId);
    }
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
    wchar_t measure[2]{};
    if (result == 0 && app.process.dwProcessId &&
        GetEnvironmentVariableW(L"WINDOW_MAGNET_MEASURE_AFTER_DRAG", measure, ARRAYSIZE(measure))) {
        std::printf("idle_measure_pid=%lu\n", app.process.dwProcessId);
        std::fflush(stdout);
        Sleep(70000);
    }
    const bool sawEnd = ended || (mode == L"release-destroy" && nativeEnd);
    return result || !started || !sawEnd ? (result ? result : 1) : 0;
}
