#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {
struct Process {
    PROCESS_INFORMATION value{};
    ~Process() {
        if (value.hThread) CloseHandle(value.hThread);
        if (value.hProcess) CloseHandle(value.hProcess);
    }

    bool start(const std::wstring& path, const std::wstring& arguments = {}) {
        STARTUPINFOW info{};
        info.cb = sizeof(info);
        auto command = L"\"" + path + L"\" " + arguments;
        return CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
            nullptr, nullptr, &info, &value) != FALSE;
    }
};

struct Search {
    const wchar_t* className;
    DWORD pid{};
    std::wstring_view titleFilter;
    std::vector<HWND> found;
    void run() {
        found.clear();
        EnumWindows([](HWND hwnd, LPARAM parameter) -> BOOL {
            auto& s = *reinterpret_cast<Search*>(parameter);
            DWORD pid{};
            GetWindowThreadProcessId(hwnd, &pid);
            if (s.pid && s.pid != pid) return TRUE;
            if (s.className) {
                wchar_t cls[96]{};
                if (!GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) || std::wstring_view(cls) != s.className) return TRUE;
            }
            if (!s.titleFilter.empty()) {
                wchar_t title[512]{};
                if (!GetWindowTextW(hwnd, title, ARRAYSIZE(title)) ||
                    std::wstring_view(title).find(s.titleFilter) == std::wstring_view::npos) return TRUE;
            }
            if (!IsWindowVisible(hwnd) && s.className) return TRUE;
            s.found.push_back(hwnd);
            return TRUE;
        }, reinterpret_cast<LPARAM>(this));
    }
};

void quitMagnet(Process& app) {
    Search search{nullptr, app.value.dwProcessId, {}, {}};
    search.run();
    for (const auto hwnd : search.found) {
        wchar_t cls[128]{};
        if (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) && std::wstring_view(cls).starts_with(L"WindowMagnet.Tray."))
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
    if (app.value.hProcess) WaitForSingleObject(app.value.hProcess, 3000);
}

bool frame(HWND hwnd, RECT& value) {
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &value, sizeof(value)));
}

bool closeEnough(POINT left, POINT right) {
    return std::abs(left.x - right.x) <= 2 && std::abs(left.y - right.y) <= 2;
}

struct Pointer {
    POINT saved{}, expected{};
    bool positioning{}, down{};
    bool mouse(DWORD flags) {
        INPUT action{};
        action.type = INPUT_MOUSE;
        action.mi.dwFlags = flags;
        return SendInput(1, &action, sizeof(action)) == 1;
    }
    bool owned(HWND target) const {
        POINT here{};
        return GetCursorPos(&here) && GetForegroundWindow() == target &&
               (!positioning || closeEnough(here, expected));
    }
    bool move(HWND target, POINT next, DWORD delay) {
        if (!owned(target) || !SetCursorPos(next.x, next.y)) return false;
        positioning = true;
        expected = next;
        Sleep(delay);
        return owned(target);
    }
    void release() {
        if (down) mouse(MOUSEEVENTF_LEFTUP);
        down = false;
    }
    ~Pointer() {
        release();
        POINT here{};
        if (positioning && GetCursorPos(&here) && closeEnough(here, expected)) SetCursorPos(saved.x, saved.y);
    }
};

POINT caption(HWND hwnd, RECT outer, RECT visible, UINT dpi) {
    const int band = MulDiv(34, dpi, 96);
    const auto hit = [hwnd](POINT p) {
        DWORD_PTR value{};
        return GetAncestor(WindowFromPoint(p), GA_ROOT) == hwnd &&
            SendMessageTimeoutW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(p.x, p.y),
                SMTO_ABORTIFHUNG | SMTO_BLOCK, 20, &value) && value == HTCAPTION;
    };
    // Try the empty title area to the left of native caption buttons.
    for (int y = 8; y < band; y += 6) {
        for (long x = visible.right - MulDiv(165, dpi, 96); x > visible.left + 42; x -= 36) {
            POINT p{x, outer.top + y};
            if (hit(p)) return p;
        }
    }
    return {LONG_MIN, LONG_MIN};
}

int verify(HWND hwnd, HWND anchor, RECT work, bool screen, bool resize) {
    if (!hwnd || !anchor || IsZoomed(hwnd) || IsIconic(hwnd)) return 2;
    const BOOL activated = SetForegroundWindow(hwnd);
    Sleep(140);
    if ((!activated && GetForegroundWindow() != hwnd) || GetSystemMetrics(SM_SWAPBUTTON) ||
         (GetAsyncKeyState(VK_LBUTTON) & 0x8000) || (GetAsyncKeyState(VK_SHIFT) & 0x8000)) return 2;

    RECT visible{}, limits{}, outer{};
    if (!frame(hwnd, visible) || !frame(anchor, limits) || !GetWindowRect(hwnd, &outer)) return 2;
    const UINT dpi = GetDpiForWindow(hwnd);
    POINT origin = {};
    if (resize) {
        origin = {outer.right - 3, (outer.top + outer.bottom) / 2};
        DWORD_PTR hit{};
        if (!SendMessageTimeoutW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(origin.x, origin.y),
                SMTO_ABORTIFHUNG | SMTO_BLOCK, 20, &hit) || hit != HTRIGHT) return 2;
    } else origin = caption(hwnd, outer, visible, dpi);
    if (origin.x == LONG_MIN) { std::puts("SKIP caption hit unavailable"); return 2; }
    const long boundary = screen ? work.left : limits.left;
    const long gap = screen ? visible.left - boundary : boundary - visible.right;
    if (gap <= 40 || gap > 190) { std::printf("SKIP bad setup gap=%ld\n", gap); return 2; }

    Pointer pointer;
    if (!GetCursorPos(&pointer.saved) || !pointer.move(hwnd, origin, 70) ||
        GetAncestor(WindowFromPoint(origin), GA_ROOT) != hwnd || !pointer.mouse(MOUSEEVENTF_LEFTDOWN)) return 2;
    pointer.down = true;
    Sleep(70);

    constexpr int varied[]{4,9,3,11,5,7,12,6};
    constexpr DWORD delays[]{14,36,21,11,47,19,28,32};
    const auto next = [&](long amount, long dy, DWORD delay) {
        POINT p{origin.x + (screen ? -amount : amount), origin.y + dy};
        return pointer.move(hwnd, p, delay);
    };
    const long stop = gap - 23;
    size_t sample = 0;
    for (long amount = 5; amount < stop; amount += varied[sample++ % ARRAYSIZE(varied)]) {
        const long dy = resize || screen ? 0 : static_cast<long>(sample % 3) - 1;
        if (!next(amount, dy, delays[sample % ARRAYSIZE(delays)])) return 2;
    }
    if (!next(stop, 0, 175)) return 2;
    RECT aligned{};
    if (!frame(hwnd, aligned)) return 2;
    const long error = (screen ? aligned.left : aligned.right) - boundary;
    const bool first = std::abs(error) <= 1;
    bool noResistance = true;
    if (!screen && !resize) {
        if (!next(gap + 12, 0, 120)) return 2;
        RECT passed{};
        noResistance = frame(hwnd, passed) && passed.right >= boundary + 7;
        if (!next(gap + 26, 0, 70) || !next(gap + 17, 0, 125)) return 2;
        RECT reversed{};
        if (!frame(hwnd, reversed)) return 2;
        std::printf("reverse_gap=%ld ", reversed.right - boundary);
    }
    pointer.release();
    RECT end{}, later{};
    Sleep(95);
    const bool sampled = frame(hwnd, end);
    Sleep(230);
    const bool still = sampled && frame(hwnd, later) && EqualRect(&end, &later);
    const bool preserved = resize ? visible.left == aligned.left && visible.top == aligned.top &&
        visible.bottom == aligned.bottom : visible.right - visible.left == aligned.right - aligned.left &&
        visible.bottom - visible.top == aligned.bottom - aligned.top;
    std::printf("dpi=%u gap=%ld requested_gap=23 approach_error=%ld aligned=%d free_crossing=%d "
                "shape_preserved=%d stable_after_release=%d\n", dpi, gap, error, first, noResistance, preserved, still);
    return first && noResistance && preserved && still ? 0 : 1;
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 4 && argc != 5) {
        std::puts("Usage: wm_real_windows <test-exe> <sandbox-folder> explorer|firefox|native [screen|resize]");
        return 2;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto sandbox = std::filesystem::absolute(argv[2]);
    const auto name = std::wstring_view(argv[3]);
    const std::wstring_view operation = argc == 5 ? argv[4] : L"move";
    const bool screen = operation == L"screen";
    const bool resize = operation == L"resize";
    if (!std::filesystem::is_directory(sandbox)) return 2;

    Process magnet, target;
    if (!magnet.start(std::filesystem::absolute(argv[1]).wstring()) ||
        WaitForInputIdle(magnet.value.hProcess, 4000) != 0) {
        if (magnet.value.dwProcessId) quitMagnet(magnet);
        return 2;
    }

    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, ARRAYSIZE(system));
    Search windows{nullptr, 0, {}, {}};
    HWND tested{};
    if (name == L"explorer") {
        const auto folder = sandbox / L"WindowMagnet-Test-Explorer";
        std::filesystem::create_directories(folder);
        windows.className = L"CabinetWClass";
        windows.run();
        const auto before = windows.found;
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr,
                                                     nullptr, SW_SHOWNORMAL)) > 32) {
            windows.titleFilter = L"WindowMagnet-Test-Explorer";
            for (unsigned i = 0; !tested && i < 40; ++i) {
                windows.run();
                for (auto item : windows.found)
                    if (std::ranges::find(before, item) == before.end()) { tested = item; break; }
                if (!tested) Sleep(100);
            }
        }
    } else if (name == L"firefox") {
        const auto folder = sandbox / L"Firefox-isolated";
        std::filesystem::create_directories(folder);
        const auto preferences = folder / L"user.js";
        {
            std::ofstream file(preferences, std::ios::binary);
            file << "user_pref(\"browser.shell.checkDefaultBrowser\", false);\n"
                    "user_pref(\"browser.aboutwelcome.enabled\", false);\n"
                    "user_pref(\"browser.startup.homepage_override.mstone\", \"ignore\");\n"
                    "user_pref(\"datareporting.policy.dataSubmissionEnabled\", false);\n"
                    "user_pref(\"toolkit.telemetry.enabled\", false);\n"
                    "user_pref(\"app.update.auto\", false);\n";
        }
        wchar_t programFiles[512]{};
        GetEnvironmentVariableW(L"ProgramFiles", programFiles, ARRAYSIZE(programFiles));
        const auto firefox = std::filesystem::path(programFiles) / L"Mozilla Firefox\\firefox.exe";
        if (std::filesystem::is_regular_file(firefox) && target.start(firefox.wstring(),
            L"-no-remote -offline -profile \"" + folder.wstring() + L"\" -new-window about:blank")) {
            windows.className = L"MozillaWindowClass";
            windows.pid = target.value.dwProcessId;
        }
    } else if (name == L"native") {
        const auto program = std::filesystem::path(system) / L"odbcad32.exe";
        if (target.start(program.wstring())) {
            windows.className = L"#32770";
            windows.pid = target.value.dwProcessId;
        }
    }
    if (!tested && windows.pid) for (unsigned i = 0; i < 65; ++i) {
        windows.run();
        if (!windows.found.empty()) { tested = windows.found.front(); break; }
        Sleep(100);
    }

    int result = 2;
    if (tested) {
        POINT pointer{};
        GetCursorPos(&pointer);
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (GetMonitorInfoW(MonitorFromPoint(pointer, MONITOR_DEFAULTTONEAREST), &monitor) &&
            monitor.rcWork.right - monitor.rcWork.left >= 1100 &&
            monitor.rcWork.bottom - monitor.rcWork.top >= 630) {
            const RECT work = monitor.rcWork;
            if (IsZoomed(tested) || IsIconic(tested)) ShowWindowAsync(tested, SW_RESTORE);
            const int x = work.left + 145;
            const int y = work.top + 125;
            const bool regular = name != L"native";
            SetWindowPos(tested, nullptr, x, y, 540, 405,
                         SWP_NOACTIVATE | SWP_NOZORDER | (regular ? 0 : SWP_NOSIZE));
            Sleep(240);
            RECT fixture{};
            if (frame(tested, fixture)) {
                const auto instance = GetModuleHandleW(nullptr);
                WNDCLASSW cls{};
                cls.lpfnWndProc = DefWindowProcW;
                cls.hInstance = instance;
                cls.lpszClassName = L"WindowMagnet.ExternalAnchor";
                cls.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
                RegisterClassW(&cls);
                const auto anchor = CreateWindowW(cls.lpszClassName, L"Window Magnet Test Anchor",
                    WS_OVERLAPPEDWINDOW, fixture.right + (screen ? 280 : 78), y, 270, 335,
                    nullptr, nullptr, instance, nullptr);
                if (anchor) {
                    ShowWindow(anchor, SW_SHOWNA);
                    Sleep(100);
                    result = verify(tested, anchor, work, screen, resize);
                    DestroyWindow(anchor);
                }
            }
        }
        PostMessageW(tested, WM_CLOSE, 0, 0);
        if (target.value.hProcess) WaitForSingleObject(target.value.hProcess, 3000);
    } else std::puts("SKIP no newly created matching application window");
    quitMagnet(magnet);
    return result;
}
