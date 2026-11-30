#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "resource.h"

namespace {
unsigned passed{}, failed{}, skipped{};
constexpr wchar_t dialogTitle[] = L"Window Magnet v1.0.4 — 設定";
constexpr wchar_t trayPrefix[] = L"WindowMagnet.Tray.";
constexpr UINT trayCallback = WM_APP + 1;
std::wstring application;
std::filesystem::path ini;

void check(const char* name, bool condition) {
    if (condition) ++passed;
    else { ++failed; std::printf("FAIL %s\n", name); }
}
void skip(const char* name) { ++skipped; std::printf("SKIP %s\n", name); }

struct Process {
    PROCESS_INFORMATION info{};
    ~Process() {
        if (info.hThread) CloseHandle(info.hThread);
        if (info.hProcess) CloseHandle(info.hProcess);
    }
    bool start() {
        STARTUPINFOW start{};
        start.cb = sizeof(start);
        auto command = L"\"" + application + L"\"";
        return CreateProcessW(application.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                              nullptr, nullptr, &start, &info) != FALSE;
    }
};

HWND find(DWORD pid, bool dialog = false) {
    struct Search {
        DWORD pid;
        bool dialog;
        HWND result{};
    } search{pid, dialog};
    EnumWindows([](HWND hwnd, LPARAM argument) -> BOOL {
        auto& s = *reinterpret_cast<Search*>(argument);
        DWORD pid{};
        GetWindowThreadProcessId(hwnd, &pid);
        if (s.pid != pid) return TRUE;
        wchar_t text[192]{};
        if (s.dialog) {
            GetWindowTextW(hwnd, text, ARRAYSIZE(text));
            if (!IsWindowVisible(hwnd) || std::wstring_view(text) != dialogTitle) return TRUE;
        } else {
            GetClassNameW(hwnd, text, ARRAYSIZE(text));
            if (!std::wstring_view(text).starts_with(trayPrefix)) return TRUE;
        }
        s.result = hwnd;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.result;
}

HWND waitWindow(DWORD pid, bool dialog = false) {
    for (unsigned i = 0; i < 100; ++i) {
        if (auto hwnd = find(pid, dialog)) return hwnd;
        Sleep(25);
    }
    return nullptr;
}

bool waitClosed(HWND window) {
    for (unsigned i = 0; i < 60; ++i) {
        if (!IsWindow(window)) return true;
        Sleep(25);
    }
    return !IsWindow(window);
}

bool send(HWND window, UINT message, WPARAM w = 0, LPARAM l = 0, DWORD_PTR* output = nullptr) {
    DWORD_PTR ignored{};
    return window && SendMessageTimeoutW(window, message, w, l, SMTO_BLOCK | SMTO_ABORTIFHUNG,
                                         1000, output ? output : &ignored);
}

void click(HWND dialog, unsigned id) {
    PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED),
                 reinterpret_cast<LPARAM>(GetDlgItem(dialog, static_cast<int>(id))));
}
void setText(HWND dialog, int id, const wchar_t* text) {
    send(GetDlgItem(dialog, id), WM_SETTEXT, 0, reinterpret_cast<LPARAM>(text));
}
int numeric(HWND dialog, int id) {
    wchar_t value[16]{};
    send(GetDlgItem(dialog, id), WM_GETTEXT, ARRAYSIZE(value), reinterpret_cast<LPARAM>(value));
    return _wtoi(value);
}

std::string settingBytes() {
    std::ifstream file(ini, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}
bool contains(std::string_view bytes) { return settingBytes().find(bytes) != std::string::npos; }
bool waitSetting(std::string_view bytes) {
    for (unsigned i = 0; i < 60; ++i) {
        if (contains(bytes)) return true;
        Sleep(25);
    }
    return false;
}

HWND errorDialog(HWND owner, DWORD pid) {
    for (unsigned i = 0; i < 60; ++i) {
        const auto popup = GetLastActivePopup(owner);
        DWORD actual{};
        GetWindowThreadProcessId(popup, &actual);
        if (popup && popup != owner && IsWindowVisible(popup) && actual == pid) return popup;
        Sleep(25);
    }
    return nullptr;
}

struct Stats {
    unsigned long long cpu{};
    SIZE_T working{}, privateBytes{}, privateWorking{};
    DWORD handles{}, gdi{}, user{}, threads{};
};
unsigned long long value(FILETIME time) {
    ULARGE_INTEGER result{};
    result.HighPart = time.dwHighDateTime;
    result.LowPart = time.dwLowDateTime;
    return result.QuadPart;
}
bool sample(const Process& process, Stats& stats) {
    const auto handle = process.info.hProcess;
    FILETIME create{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(handle, &create, &exit, &kernel, &user) ||
        !GetProcessHandleCount(handle, &stats.handles)) return false;
    stats.cpu = value(kernel) + value(user);
    PROCESS_MEMORY_COUNTERS_EX2 memory{};
    memory.cb = sizeof(memory);
    if (!GetProcessMemoryInfo(handle, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)))
        return false;
    stats.working = memory.WorkingSetSize;
    stats.privateBytes = memory.PrivateUsage;
    stats.privateWorking = memory.PrivateWorkingSetSize;
    stats.gdi = GetGuiResources(handle, GR_GDIOBJECTS);
    stats.user = GetGuiResources(handle, GR_USEROBJECTS);
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Thread32First(snapshot, &entry)) do {
        if (entry.th32OwnerProcessID == process.info.dwProcessId) ++stats.threads;
        entry.dwSize = sizeof(entry);
    } while (Thread32Next(snapshot, &entry));
    CloseHandle(snapshot);
    return true;
}
void print(const char* label, const Stats& s) {
    std::printf("%s private_working=%zu working=%zu private_bytes=%zu handles=%lu GDI=%lu USER=%lu threads=%lu\n",
                label, s.privateWorking, s.working, s.privateBytes, s.handles, s.gdi, s.user, s.threads);
}
void measure(const Process& process, bool longSample) {
    Sleep(longSample ? 6500 : 1700);
    Stats a, b;
    const auto start = GetTickCount64();
    if (!sample(process, a)) { check("resource baseline", false); return; }
    if (longSample) {
        for (int i = 0; i < 6; ++i) {
            Sleep(i < 5 ? 10000 : 11000);
            Stats warm;
            if (sample(process, warm) && i < 5 && (i == 1 || i == 3)) print("idle_intermediate", warm);
        }
    }
    if (!sample(process, b)) { check("resource final", false); return; }
    print("idle_before", a);
    print("idle_after", b);
    if (longSample) {
        const auto ms = GetTickCount64() - start;
        const double cpuMs = static_cast<double>(b.cpu - a.cpu) / 10000;
        const auto processors = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        const double cpuPercent = 100 * cpuMs / static_cast<double>(ms);
        std::printf("idle_duration_ms=%llu cpu_delta_ms=%.3f cpu_percent_single_core=%.5f "
                    "logical_processors=%lu cpu_percent_system_capacity=%.5f\n",
                    ms, cpuMs, cpuPercent, processors, processors ? cpuPercent / processors : 0);
        check("idle sample reaches 60 seconds", ms >= 60000);
    }
}
bool stop(const Process& process, HWND tray) {
    if (tray) PostMessageW(tray, WM_COMMAND, IDM_QUIT, 0);
    if (WaitForSingleObject(process.info.hProcess, 3500) == WAIT_OBJECT_0) {
        DWORD exit{};
        return GetExitCodeProcess(process.info.hProcess, &exit) && !exit;
    }
    return false;
}
bool layout(HWND dialog) {
    RECT client{};
    if (!GetWindowRect(dialog, &client)) return false;
    constexpr int ids[]{IDC_ENABLED, IDC_AUTOSTART, IDC_SCREEN, IDC_OUTER, IDC_INNER, IDC_CORNERS,
        IDC_MOVE, IDC_RESIZE, IDC_MODIFIER, IDC_RANGE, IDC_ATTRACTION, IDC_REPULSION, IDC_DISABLE_REPULSION, IDC_SPEED,
        IDC_EXCLUSIONS, IDC_EXE, IDC_ADD, IDC_BROWSE, IDC_REMOVE, IDC_DEFAULTS, IDOK, IDC_APPLY, IDCANCEL};
    std::vector<RECT> extents;
    for (const auto id : ids) {
        RECT rect{};
        if (!GetWindowRect(GetDlgItem(dialog, id), &rect) || rect.left < client.left || rect.top < client.top ||
            rect.right > client.right || rect.bottom > client.bottom) return false;
        RECT overlap{};
        for (const auto& other : extents) if (IntersectRect(&overlap, &rect, &other)) return false;
        extents.push_back(rect);
    }
    return AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(dialog), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}

enum class RunState { absent, own, other };
RunState testRunState(bool cleanup = false) {
    HKEY key{};
    auto rc = RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                            0, KEY_QUERY_VALUE | (cleanup ? KEY_SET_VALUE : 0), &key);
    if (rc == ERROR_FILE_NOT_FOUND) return RunState::absent;
    if (rc) return RunState::other;
    wchar_t value[512]{};
    DWORD type{}, bytes = sizeof(value) - sizeof(wchar_t);
    rc = RegQueryValueExW(key, L"Window Magnet", nullptr, &type, reinterpret_cast<BYTE*>(value), &bytes);
    RunState state = RunState::other;
    if (rc == ERROR_FILE_NOT_FOUND) state = RunState::absent;
    const auto command = L"\"" + application + L"\"";
    if (!rc && type == REG_SZ && command == value) {
        state = RunState::own;
        if (cleanup) RegDeleteValueW(key, L"Window Magnet");
    }
    RegCloseKey(key);
    return state;
}

void autostart(HWND dialog) {
    if (testRunState() != RunState::absent) { skip("Run entry already present or inaccessible"); return; }
    send(GetDlgItem(dialog, IDC_AUTOSTART), BM_SETCHECK, BST_CHECKED);
    click(dialog, IDC_AUTOSTART);
    click(dialog, IDC_APPLY);
    check("explicit auto-start sets quoted absolute Run value", waitSetting("AutoStart=1") &&
          testRunState() == RunState::own);
    send(GetDlgItem(dialog, IDC_AUTOSTART), BM_SETCHECK, BST_UNCHECKED);
    click(dialog, IDC_AUTOSTART);
    click(dialog, IDC_APPLY);
    check("auto-start removal leaves no own registration", waitSetting("AutoStart=0") &&
          testRunState() == RunState::absent);
    testRunState(true);
}

int fontPoints(HWND dialog) {
    wchar_t text[128]{};
    const HWND hint = GetDlgItem(dialog, IDC_FONT_HINT);
    if (!send(hint, WM_GETTEXT, ARRAYSIZE(text), reinterpret_cast<LPARAM>(text))) return 0;
    const wchar_t* first = text;
    while (*first && (*first < L'0' || *first > L'9')) ++first;
    return _wtoi(first);
}

bool wheelFont(HWND dialog, short delta, bool control = true) {
    return send(dialog, WM_MOUSEWHEEL, MAKEWPARAM(control ? MK_CONTROL : 0, delta));
}

HWND fontIntegration(const Process& process, HWND tray, HWND dialog) {
    if (GetForegroundWindow() != dialog) {
        skip("font preview needs the settings window foreground");
        return dialog;
    }
    const auto pid = process.info.dwProcessId;
    const HWND input = GetDlgItem(dialog, IDC_EXE);
    constexpr auto unfinished = L"入力途中";
    setText(dialog, IDC_EXE, unfinished);
    send(dialog, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(input), TRUE);
    const auto measure = [dialog] {
        RECT r{};
        GetWindowRect(GetDlgItem(dialog, IDC_ATTRACTION), &r);
        return r.bottom - r.top;
    };
    const auto normalHeight = measure();
    check("default font is 11 pt", fontPoints(dialog) == 11 && contains("FontSizePt=11"));
    wheelFont(dialog, 120, false);
    wheelFont(dialog, 40);
    wheelFont(dialog, 40);
    check("normal wheel and fractional wheel preserve size before a notch", fontPoints(dialog) == 11);
    wheelFont(dialog, 40);
    check("third fractional wheel increases one pt", fontPoints(dialog) == 12);
    wheelFont(dialog, 120);
    check("13 pt preview", fontPoints(dialog) == 13);
    wheelFont(dialog, 120);
    wheelFont(dialog, 120);
    check("14 pt clamps and resizes controls", fontPoints(dialog) == 14 && measure() > normalHeight);
    check("font preview does not write INI", contains("FontSizePt=11"));
    bool steps = true;
    for (int want = 13; want >= 9; --want) {
        wheelFont(dialog, -120);
        steps = steps && fontPoints(dialog) == want;
    }
    wheelFont(dialog, -120);
    check("all six stages and lower clamp", steps && fontPoints(dialog) == 9 && measure() < normalHeight);
    wchar_t typed[64]{};
    send(input, WM_GETTEXT, ARRAYSIZE(typed), reinterpret_cast<LPARAM>(typed));
    GUITHREADINFO focus{};
    focus.cbSize = sizeof(focus);
    const auto thread = GetWindowThreadProcessId(dialog, nullptr);
    check("font changes preserve HWND, draft text and focus", IsWindow(input) &&
          std::wstring_view(typed) == unfinished && GetGUIThreadInfo(thread, &focus) && focus.hwndFocus == input);

    const auto gdi = GetGuiResources(process.info.hProcess, GR_GDIOBJECTS);
    DWORD handles{};
    GetProcessHandleCount(process.info.hProcess, &handles);
    bool roundTrips = true;
    for (int i = 0; i < 30; ++i) {
        roundTrips = wheelFont(dialog, 600) && fontPoints(dialog) == 14 &&
                     wheelFont(dialog, -600) && fontPoints(dialog) == 9 && roundTrips;
    }
    const auto gdiAfter = GetGuiResources(process.info.hProcess, GR_GDIOBJECTS);
    DWORD handlesAfter{};
    GetProcessHandleCount(process.info.hProcess, &handlesAfter);
    std::printf("font_repeats=30 GDI=%lu->%lu handle=%lu->%lu\n", gdi, gdiAfter, handles, handlesAfter);
    check("font round trips preserve GDI and handle counts", roundTrips && gdi && handles &&
          gdiAfter <= gdi + 1 && handlesAfter <= handles + 2);

    wheelFont(dialog, 480);
    click(dialog, IDC_APPLY);
    check("font Apply saves 13 pt", waitSetting("FontSizePt=13") && IsWindow(dialog));
    wheelFont(dialog, -120);
    click(dialog, IDCANCEL);
    check("font Cancel preserves applied value", waitClosed(dialog) && contains("FontSizePt=13"));
    PostMessageW(tray, trayCallback, 0, WM_LBUTTONDBLCLK);
    dialog = waitWindow(pid, true);
    check("reopened settings restore applied 13 pt", dialog && fontPoints(dialog) == 13);
    return dialog;
}

bool repulsionMode(HWND dialog, bool disabled, int value, const wchar_t* resistance) {
    wchar_t text[128]{};
    DWORD_PTR position{};
    const auto slider = GetDlgItem(dialog, IDC_REPULSION_SLIDER);
    return dialog && IsDlgButtonChecked(dialog, IDC_DISABLE_REPULSION) ==
           static_cast<UINT>(disabled ? BST_CHECKED : BST_UNCHECKED) &&
           IsWindowEnabled(slider) == !disabled && IsWindowEnabled(GetDlgItem(dialog, IDC_REPULSION)) == !disabled &&
           send(slider, WM_USER, 0, 0, &position) && position == static_cast<DWORD_PTR>(value) &&
           numeric(dialog, IDC_REPULSION) == value &&
           send(GetDlgItem(dialog, IDC_DISTANCE), WM_GETTEXT, ARRAYSIZE(text), reinterpret_cast<LPARAM>(text)) &&
           std::wstring_view(text).find(resistance) != std::wstring_view::npos;
}

void gui(const Process& process, HWND tray, bool benchmark, bool tryAutostart) {
    const auto pid = process.info.dwProcessId;
    auto dialog = waitWindow(pid, true);
    check("first launch shows settings", dialog != nullptr);
    check("first launch creates BOM INI", settingBytes().starts_with("\xef\xbb\xbf[General]") && contains("FirstRun=0"));
    if (!dialog) return;
    std::printf("settings_dpi=%u monitor_count=%d\n", GetDpiForWindow(dialog), GetSystemMetrics(SM_CMONITORS));
    check("PMv2 controls inside dialog without overlapping", layout(dialog));
    DWORD pidUnused{};
    const auto thread = GetWindowThreadProcessId(dialog, &pidUnused);
    GUITHREADINFO focus{};
    focus.cbSize = sizeof(focus);
    const auto enable = GetDlgItem(dialog, IDC_ENABLED);
    send(dialog, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(enable), TRUE);
    const bool wasFocused = GetGUIThreadInfo(thread, &focus) && focus.hwndFocus == enable;
    if (wasFocused) {
        PostMessageW(enable, WM_KEYDOWN, VK_TAB, 1);
        Sleep(90);
        check("Tab advances focus to auto-start", GetGUIThreadInfo(thread, &focus) &&
              focus.hwndFocus == GetDlgItem(dialog, IDC_AUTOSTART));
    } else skip("keyboard focus belongs to another foreground window");

    check("initial controls", numeric(dialog, IDC_RANGE) == 15 && numeric(dialog, IDC_ATTRACTION) == 75 &&
          numeric(dialog, IDC_REPULSION) == 15 && numeric(dialog, IDC_SPEED) == 26);
    dialog = fontIntegration(process, tray, dialog);
    if (!dialog) return;

    const auto disableRepulsion = GetDlgItem(dialog, IDC_DISABLE_REPULSION);
    check("first-run repulsion checkbox is OFF and persisted",
          repulsionMode(dialog, false, 15, L"反発抵抗 2 px") && contains("DisableRepulsion=0"));
    setText(dialog, IDC_REPULSION, L"50");
    setText(dialog, IDC_REPULSION, L"101");
    const auto beforeMode = settingBytes();
    send(disableRepulsion, BM_CLICK);
    check("ON restores last valid force, previews zero resistance and leaves INI intact",
          repulsionMode(dialog, true, 50, L"反発抵抗 0 px") && settingBytes() == beforeMode);
    send(dialog, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(GetDlgItem(dialog, IDC_ATTRACTION)), TRUE);
    send(dialog, WM_NEXTDLGCTL);
    check("Tab skips the disabled repulsion controls",
          GetGUIThreadInfo(thread, &focus) && focus.hwndFocus == disableRepulsion);
    if (GetForegroundWindow() == dialog) {
        const auto points = fontPoints(dialog);
        wheelFont(dialog, -120);
        check("font preview preserves the checkbox and saved-force preview",
              fontPoints(dialog) == points - 1 && repulsionMode(dialog, true, 50, L"反発抵抗 0 px"));
        wheelFont(dialog, 120);
    } else skip("repulsion checkbox font preview needs foreground");
    click(dialog, IDC_APPLY);
    check("Apply saves ON with the last valid force", waitSetting("DisableRepulsion=1") && contains("RepulsionForce=50"));
    send(disableRepulsion, BM_CLICK);
    check("OFF instantly restores the configured resistance", repulsionMode(dialog, false, 50, L"反発抵抗 8 px"));
    click(dialog, IDC_APPLY);
    check("Apply saves OFF with the same force", waitSetting("DisableRepulsion=0") && contains("RepulsionForce=50"));

    const auto speedEdit = GetDlgItem(dialog, IDC_SPEED);
    const auto fastToggle = GetDlgItem(dialog, IDC_FAST);
    setText(dialog, IDC_SPEED, L"101");
    send(fastToggle, BM_SETCHECK, BST_UNCHECKED);
    click(dialog, IDC_FAST);
    click(dialog, IDC_APPLY);
    const bool disabledNumericSaved = waitSetting("DisableOnFastMove=0");
    check("disabled invalid speed resets to the applied value and allows Apply",
          disabledNumericSaved && !IsWindowEnabled(speedEdit) && numeric(dialog, IDC_SPEED) == 26 &&
          contains("SpeedThreshold=26"));
    if (!disabledNumericSaved) {
        if (const auto popup = errorDialog(dialog, pid)) PostMessageW(popup, WM_COMMAND, IDOK, 0);
    }
    send(fastToggle, BM_SETCHECK, BST_CHECKED);
    click(dialog, IDC_FAST);
    setText(dialog, IDC_SPEED, L"31");
    send(fastToggle, BM_SETCHECK, BST_UNCHECKED);
    click(dialog, IDC_FAST);
    click(dialog, IDC_APPLY);
    check("valid speed remains editable after re-enabling and persists when disabled again",
          waitSetting("SpeedThreshold=31") && contains("DisableOnFastMove=0"));
    send(fastToggle, BM_SETCHECK, BST_CHECKED);
    click(dialog, IDC_FAST);
    setText(dialog, IDC_SPEED, L"26");

    setText(dialog, IDC_ATTRACTION, L"43");
    setText(dialog, IDC_REPULSION, L"9");
    DWORD_PTR position{};
    check("numeric input updates slider independently", send(GetDlgItem(dialog, IDC_ATTRACTION_SLIDER),
          WM_USER, 0, 0, &position) && position == 43 && numeric(dialog, IDC_REPULSION) == 9);
    click(dialog, IDC_APPLY);
    check("Apply writes both values and leaves dialog open", waitSetting("AttractionForce=43") &&
          contains("RepulsionForce=9") && IsWindow(dialog));

    setText(dialog, IDC_ATTRACTION, L"102");
    click(dialog, IDOK);
    if (const auto popup = errorDialog(dialog, pid)) {
        check("invalid number rejected, dialog stays open", IsWindow(dialog) && contains("AttractionForce=43"));
        PostMessageW(popup, WM_COMMAND, IDOK, 0);
    } else check("invalid number shows validation", false);
    setText(dialog, IDC_ATTRACTION, L"22");
    send(disableRepulsion, BM_CLICK);
    check("preview ON can be canceled without writing", contains("DisableRepulsion=0"));
    click(dialog, IDCANCEL);
    check("Cancel discards pending edit", waitClosed(dialog) && contains("AttractionForce=43"));

    Process duplicate;
    const bool duplicateStarted = duplicate.start();
    bool duplicateExited = duplicateStarted && WaitForSingleObject(duplicate.info.hProcess, 2600) == WAIT_OBJECT_0;
    DWORD exitCode{};
    if (duplicateExited) duplicateExited = GetExitCodeProcess(duplicate.info.hProcess, &exitCode) && !exitCode;
    check("second process exits and shows existing settings", duplicateExited && (dialog = waitWindow(pid, true)));
    if (!dialog) return;

    setText(dialog, IDC_EXE, L"検証用.exe");
    click(dialog, IDC_ADD);
    Sleep(90);
    click(dialog, IDC_APPLY);
    check("manual Unicode executable exclusion persisted", waitSetting("Exe1=検証用.exe"));
    setText(dialog, IDC_EXE, L"検証用.EXE");
    click(dialog, IDC_ADD);
    if (const auto popup = errorDialog(dialog, pid)) {
        check("duplicate exclusion rejected", !contains("Exe2="));
        PostMessageW(popup, WM_COMMAND, IDOK, 0);
    } else check("duplicate exclusion shows validation", false);
    click(dialog, IDC_REMOVE);
    click(dialog, IDC_APPLY);
    check("selected exclusion removed", waitSetting("Count=0") && !contains("Exe1="));

    setText(dialog, IDC_ATTRACTION, L"61");
    const auto modeButton = GetDlgItem(dialog, IDC_DISABLE_REPULSION);
    send(modeButton, BM_CLICK);
    PostMessageW(dialog, WM_CLOSE, 0, 0);
    check("window close discards pending edit", waitClosed(dialog) && contains("AttractionForce=43"));
    check("window close discards pending repulsion mode", contains("DisableRepulsion=0"));
    PostMessageW(tray, trayCallback, 0, WM_LBUTTONDBLCLK);
    dialog = waitWindow(pid, true);
    check("tray double-click handler reopens", dialog != nullptr);
    if (!dialog) return;
    send(GetDlgItem(dialog, IDC_DISABLE_REPULSION), BM_CLICK);
    click(dialog, IDC_DEFAULTS);
    Sleep(80);
    check("factory defaults reset the repulsion checkbox", repulsionMode(dialog, false, 15, L"反発抵抗 2 px"));
    check("reset updates edit values and 11 pt preview before saving", numeric(dialog, IDC_ATTRACTION) == 75 &&
          contains("AttractionForce=43") && fontPoints(dialog) == 11);
    if (tryAutostart) autostart(dialog);
    setText(dialog, IDC_REPULSION, L"10");
    const auto old = settingBytes();
    if (SetFileAttributesW(ini.c_str(), FILE_ATTRIBUTE_READONLY)) {
        click(dialog, IDOK);
        if (const auto popup = errorDialog(dialog, pid)) {
            check("failed save leaves INI and dialog intact", IsWindow(dialog) && settingBytes() == old);
            PostMessageW(popup, WM_COMMAND, IDOK, 0);
        } else check("failed save shows error", false);
        SetFileAttributesW(ini.c_str(), FILE_ATTRIBUTE_NORMAL);
    } else skip("set temporary test INI read-only");
    if (GetForegroundWindow() == dialog) wheelFont(dialog, 120);
    const int chosenFont = fontPoints(dialog);
    send(GetDlgItem(dialog, IDC_DISABLE_REPULSION), BM_CLICK);
    check("ON preserves a valid edit immediately before OK", repulsionMode(dialog, true, 10, L"反発抵抗 0 px"));
    click(dialog, IDOK);
    check("font OK writes applied choice", waitSetting("FontSizePt=" + std::to_string(chosenFont)));
    check("OK commits and closes", waitClosed(dialog) && contains("AttractionForce=75") && contains("RepulsionForce=10"));
    check("OK persists the checkbox", contains("DisableRepulsion=1"));
    measure(process, benchmark);
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2 || argc > 4) return 2;
    bool benchmark = false, tryAutostart = false, migration = false, copiedIni = false;
    for (int i = 2; i < argc; ++i) {
        benchmark |= std::wstring_view(argv[i]) == L"--measure";
        tryAutostart |= std::wstring_view(argv[i]) == L"--autostart";
        migration |= std::wstring_view(argv[i]) == L"--migration";
        copiedIni |= std::wstring_view(argv[i]) == L"--copied-ini";
    }
    application = std::filesystem::absolute(argv[1]).wstring();
    ini = std::filesystem::path(application).parent_path() / "Window_Magnet.ini";
    if (copiedIni) {
        const auto before = settingBytes();
        if (before.empty()) return 2;
        Process app;
        if (!app.start()) return 2;
        const auto tray = waitWindow(app.info.dwProcessId);
        check("copied INI starts resident without first-run dialog", tray && !find(app.info.dwProcessId, true));
        if (tray) PostMessageW(tray, trayCallback, 0, WM_LBUTTONDBLCLK);
        const auto dialog = waitWindow(app.info.dwProcessId, true);
        check("copied INI font and attraction options are restored", dialog && fontPoints(dialog) == 13 &&
            IsDlgButtonChecked(dialog, IDC_SCREEN) == BST_CHECKED &&
            IsDlgButtonChecked(dialog, IDC_OUTER) == BST_CHECKED &&
            IsDlgButtonChecked(dialog, IDC_INNER) == BST_CHECKED &&
            IsDlgButtonChecked(dialog, IDC_CORNERS) == BST_CHECKED);
        check("copied INI process exits cleanly", stop(app, tray));
        check("copied INI bytes survive startup and exit", settingBytes() == before);
        std::printf("copied_ini: pass=%u fail=%u skip=%u\n", passed, failed, skipped);
        return failed ? 1 : 0;
    }
    if (migration) {
        const auto before = settingBytes();
        if (before.empty()) return 2;
        Process app;
        if (!app.start()) return 2;
        const auto tray = waitWindow(app.info.dwProcessId);
        check("migrated Release is resident", tray && !find(app.info.dwProcessId, true));
        check("copied values and formatting survive font backfill", waitSetting("FontSizePt=11") &&
              settingBytes().starts_with(before));
        if (benchmark && tray) measure(app, true);
        if (tray) PostMessageW(tray, trayCallback, 0, WM_LBUTTONDBLCLK);
        const auto dialog = waitWindow(app.info.dwProcessId, true);
        check("migrated UI displays the 11 pt default", dialog && fontPoints(dialog) == 11);
        check("migrated process exits cleanly", stop(app, tray));
        std::printf("migration: pass=%u fail=%u skip=%u\n", passed, failed, skipped);
        return failed ? 1 : 0;
    }
    if (std::filesystem::exists(ini)) {
        std::puts("Use a fresh test copy of Window Magnet with no adjacent INI.");
        return 2;
    }
    Process first;
    if (!first.start()) { std::printf("launch error=%lu\n", GetLastError()); return 2; }
    const auto tray = waitWindow(first.info.dwProcessId);
    check("standalone Windows executable opens tray owner", tray != nullptr);
    if (tray) gui(first, tray, benchmark, tryAutostart);
    check("explicit exit terminates process", stop(first, tray));
    Process second;
    if (second.start()) {
        const auto secondTray = waitWindow(second.info.dwProcessId);
        Sleep(250);
        check("normal startup stays resident without settings", secondTray && !find(second.info.dwProcessId, true));
        if (secondTray) {
            PostMessageW(secondTray, trayCallback, 0, WM_LBUTTONDBLCLK);
            const auto dialog = waitWindow(second.info.dwProcessId, true);
            check("restarted settings restore saved point size", dialog && fontPoints(dialog) >= 9 &&
                  contains("FontSizePt=" + std::to_string(fontPoints(dialog))));
            check("restart restores ON, disabled controls and resistance display",
                  repulsionMode(dialog, true, 10, L"反発抵抗 0 px"));
        }
        check("resident also exits cleanly", stop(second, secondTray));
    } else check("restart with saved settings", false);
    std::printf("windows_gui: pass=%u fail=%u skip=%u\n", passed, failed, skipped);
    return failed ? 1 : 0;
}
