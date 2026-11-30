#include "app.hpp"
#include <commctrl.h>
#include <shellapi.h>
#include <sddl.h>
#include <wtsapi32.h>
#include <windowsx.h>
#include <array>
#include <cwchar>
#include <utility>

namespace wm {
namespace {
constexpr auto trayCallback = WM_APP + 1;
constexpr auto showMessage = WM_APP + 2;
constexpr unsigned trayId = 1;

class ComApartment {
public:
    HRESULT status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~ComApartment() { if (SUCCEEDED(status)) CoUninitialize(); }
};

std::wstring userSid() {
    DWORD size{};
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    alignas(TOKEN_USER) std::array<BYTE, 128> buffer{};
    const BOOL ok = GetTokenInformation(token, TokenUser, buffer.data(),
                                       static_cast<DWORD>(buffer.size()), &size);
    CloseHandle(token);
    if (!ok) return {};
    LPWSTR sid{};
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &sid)) return {};
    std::wstring result(sid);
    LocalFree(sid);
    return result;
}
}

App::~App() {
    desktop_.cancel();
    if (about_) DestroyWindow(about_);
    if (dialog_) DestroyWindow(dialog_);
    if (sink_) DestroyWindow(sink_);
    if (on_) DestroyIcon(on_);
    if (off_) DestroyIcon(off_);
    if (mutex_) CloseHandle(mutex_);
}

int App::run() {
    const auto sid = userSid();
    if (sid.empty()) {
        report(nullptr, L"実行ユーザーを確認できませんでした。", ERROR_ACCESS_DENIED);
        return 1;
    }
    const auto windowClass = L"WindowMagnet.Tray." + sid;
    const auto mutexName = L"Local\\WindowMagnet." + sid;
    mutex_ = CreateMutexW(nullptr, FALSE, mutexName.c_str());
    if (!mutex_) {
        report(nullptr, L"二重起動を確認できませんでした。", GetLastError());
        return 1;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        for (unsigned i = 0; i < 50; ++i) {
            if (const auto existing = FindWindowW(windowClass.c_str(), nullptr)) {
                DWORD pid{};
                GetWindowThreadProcessId(existing, &pid);
                AllowSetForegroundWindow(pid);
                if (PostMessageW(existing, showMessage, 0, 0)) return 0;
                break;
            }
            Sleep(30);
        }
        report(nullptr, L"起動済みの Window Magnet に設定画面の表示を依頼できませんでした。", ERROR_NOT_READY);
        return 2;
    }

    executable_ = modulePath();
    const auto slash = executable_.find_last_of(L"\\/");
    if (slash == executable_.npos) {
        report(nullptr, L"EXE の配置場所を取得できませんでした。", ERROR_BAD_PATHNAME);
        return 1;
    }
    ini_ = executable_.substr(0, slash + 1) + L"Window_Magnet.ini";
    bool missingFont = false;
    const auto readError = loadSettings(ini_, settings_, &missingFont);
    const bool first = settings_.firstRun;
    bool registered = settings_.autoStart;
    const bool reconcile = !readError && !registeredAutoStart(executable_, registered) &&
                           registered != settings_.autoStart;
    if (reconcile) settings_.autoStart = registered;

    const INITCOMMONCONTROLSEX common{sizeof(common), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    if (!InitCommonControlsEx(&common)) {
        report(nullptr, L"設定画面のコントロールを初期化できませんでした。", GetLastError());
        return 1;
    }
    if (FAILED(LoadIconMetric(instance_, MAKEINTRESOURCEW(IDI_ENABLED), LIM_SMALL, &on_)) ||
        FAILED(LoadIconMetric(instance_, MAKEINTRESOURCEW(IDI_DISABLED), LIM_SMALL, &off_))) {
        report(nullptr, L"アイコンを読み込めませんでした。", ERROR_RESOURCE_DATA_NOT_FOUND);
        return 1;
    }
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSW wnd{};
    wnd.lpfnWndProc = WindowProcedure;
    wnd.hInstance = instance_;
    wnd.lpszClassName = windowClass.c_str();
    if (!RegisterClassW(&wnd)) {
        report(nullptr, L"常駐用ウィンドウを登録できませんでした。", GetLastError());
        return 1;
    }
    sink_ = CreateWindowExW(WS_EX_TOOLWINDOW, wnd.lpszClassName, versionTitle, WS_POPUP,
        0, 0, 0, 0, nullptr, nullptr, instance_, this);
    if (!sink_ || !desktop_.attach(sink_, settings_)) {
        report(nullptr, L"ウィンドウ操作の監視を開始できませんでした。", GetLastError());
        return 1;
    }
    sessionNotification_ = WTSRegisterSessionNotification(sink_, NOTIFY_FOR_THIS_SESSION) != FALSE;
    tray(true);
    if (readError) report(nullptr, L"INI を読めませんでした。初期値で動作します。", readError);
    if ((first || reconcile || missingFont) && !readError) {
        auto initial = settings_;
        initial.firstRun = false;
        const auto error = first || reconcile ? saveSettings(ini_, initial) : backfillFontSetting(ini_);
        if (error) report(nullptr, L"初回起動、または更新した設定を INI に保存できませんでした。", error);
        else settings_.firstRun = false;
    }
    if (first) configure(false);

    MSG msg{};
    int status{};
    while ((status = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        const auto window = about_ && (msg.hwnd == about_ || IsChild(about_, msg.hwnd)) ? about_ : dialog_;
        if (window && fontShortcut(msg, window)) continue;
        if (window && IsDialogMessageW(window, &msg)) {
            if (IsWindow(window)) (window == about_ ? aboutLayout_ : settingsLayout_).reveal(GetFocus());
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return status < 0 ? 1 : static_cast<int>(msg.wParam);
}

bool App::apply(const Settings& value, bool changeAutoStart, HWND parent) {
    Settings next = value;
    next.firstRun = false;
    const auto result = applySettings(ini_, executable_, next, changeAutoStart);
    if (result.error) {
        report(parent, result.registry ? L"この EXE の自動起動設定を変更できませんでした。"
            : L"INI に保存できませんでした。", result.error, result.rollback);
        return false;
    }
    desktop_.cancel();
    settings_ = std::move(next);
    tray(!trayAdded_);
    return true;
}

void App::report(HWND parent, const wchar_t* operation, DWORD code, DWORD rollback) const {
    wchar_t system[512]{}, text[768]{};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                   system, ARRAYSIZE(system), nullptr);
    if (rollback) {
        swprintf_s(text, L"%s\n\nWindows エラー %lu\n%s\n自動起動の復元にも失敗しました (エラー %lu)。",
                   operation, code, system, rollback);
    } else {
        swprintf_s(text, L"%s\n\nWindows エラー %lu\n%s", operation, code, system);
    }
    MessageBoxW(parent, text, versionTitle, MB_ICONERROR | MB_OK);
}

void App::tray(bool add) {
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = sink_;
    data.uID = trayId;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = trayCallback;
    data.hIcon = settings_.enabled ? on_ : off_;
    wcscpy_s(data.szTip, settings_.enabled ? L"Window Magnet v1.0.4 — 有効" : L"Window Magnet v1.0.4 — 無効");
    if (!add && Shell_NotifyIconW(NIM_MODIFY, &data)) return;
    trayAdded_ = Shell_NotifyIconW(NIM_ADD, &data) != FALSE;
    if (trayAdded_) {
        data.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &data);
    }
}

void App::menu(POINT point) {
    auto popup = CreatePopupMenu();
    if (!popup) return;
    AppendMenuW(popup, MF_STRING | (settings_.enabled ? MF_CHECKED : MF_UNCHECKED), IDM_ENABLED,
                L"磁性機能を有効にする(&E)");
    AppendMenuW(popup, MF_STRING, IDM_SETTINGS, L"設定(&S)");
    AppendMenuW(popup, MF_STRING, IDM_EXCLUSIONS, L"除外設定(&X)");
    AppendMenuW(popup, MF_STRING, IDM_ABOUT, L"バージョン情報(&A)");
    AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(popup, MF_STRING, IDM_QUIT, L"終了(&Q)");
    SetMenuDefaultItem(popup, IDM_SETTINGS, FALSE);
    SetForegroundWindow(sink_);
    const auto selected = TrackPopupMenu(popup, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                          point.x, point.y, 0, sink_, nullptr);
    DestroyMenu(popup);
    PostMessageW(sink_, WM_NULL, 0, 0);
    if (selected) command(static_cast<unsigned>(selected));
}

void App::command(unsigned value) {
    switch (value) {
    case IDM_ENABLED: {
        auto changed = settings_;
        changed.enabled = !changed.enabled;
        const bool same = dialog_ && (IsDlgButtonChecked(dialog_, IDC_ENABLED) == BST_CHECKED) == settings_.enabled;
        if (apply(changed, false, dialog_ ? dialog_ : sink_) && same) {
            CheckDlgButton(dialog_, IDC_ENABLED, settings_.enabled ? BST_CHECKED : BST_UNCHECKED);
            setControlState();
        }
        break;
    }
    case IDM_SETTINGS: configure(false); break;
    case IDM_EXCLUSIONS: configure(true); break;
    case IDM_ABOUT:
        about();
        break;
    case IDM_QUIT:
        if (about_) DestroyWindow(about_);
        if (dialog_) DestroyWindow(dialog_);
        DestroyWindow(sink_);
        break;
    default: break;
    }
}

LRESULT CALLBACK App::WindowProcedure(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    auto* self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        self->sink_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) return DefWindowProcW(hwnd, message, w, l);
    try { return self->message(message, w, l); }
    catch (...) {
        self->desktop_.cancel();
        return 0;
    }
}

LRESULT App::message(UINT message, WPARAM w, LPARAM l) {
    if (taskbarCreated_ && message == taskbarCreated_) {
        tray(true);
        return 0;
    }
    switch (message) {
    case showMessage:
        configure(false);
        return 0;
    case beginDragMessage:
        desktop_.begin(reinterpret_cast<HWND>(l), static_cast<DWORD>(w));
        return 0;
    case endDragMessage:
        desktop_.end(reinterpret_cast<HWND>(l), static_cast<DWORD>(w));
        return 0;
    case dragLocationMessage:
        desktop_.tick(w, true);
        return 0;
    case WM_TIMER:
        desktop_.tick(w);
        return 0;
    case WM_INPUT:
        desktop_.rawMouse(reinterpret_cast<HRAWINPUT>(l), static_cast<DWORD>(GetMessageTime()));
        return DefWindowProcW(sink_, message, w, l);
    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
    case WM_POWERBROADCAST:
    case WM_WTSSESSION_CHANGE:
        desktop_.cancel();
        if (message == WM_WTSSESSION_CHANGE && w == WTS_SESSION_UNLOCK) tray(!trayAdded_);
        if (message == WM_POWERBROADCAST && w == PBT_APMRESUMEAUTOMATIC) tray(!trayAdded_);
        return TRUE;
    case trayCallback: {
        const auto event = LOWORD(l);
        if (event == WM_LBUTTONDBLCLK || event == NIN_KEYSELECT) configure(false);
        if (event == WM_CONTEXTMENU) {
            POINT point{GET_X_LPARAM(w), GET_Y_LPARAM(w)};
            if (point.x == -1 && point.y == -1) GetCursorPos(&point);
            menu(point);
        }
        return 0;
    }
    case WM_COMMAND:
        if (!HIWORD(w) && !l) command(LOWORD(w));
        return 0;
    case WM_CLOSE:
        command(IDM_QUIT);
        return 0;
    case WM_ENDSESSION:
        if (w) command(IDM_QUIT);
        return 0;
    case WM_DESTROY: {
        desktop_.cancel();
        if (sessionNotification_) WTSUnRegisterSessionNotification(sink_);
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = sink_;
        data.uID = trayId;
        Shell_NotifyIconW(NIM_DELETE, &data);
        PostQuitMessage(0);
        return 0;
    }
    case WM_NCDESTROY: {
        const auto old = std::exchange(sink_, nullptr);
        return DefWindowProcW(old, message, w, l);
    }
    default:
        return DefWindowProcW(sink_, message, w, l);
    }
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    try {
        wm::ComApartment com;
        if (FAILED(com.status)) {
            MessageBoxW(nullptr, L"Windows のデスクトップ機能を初期化できませんでした。",
                        wm::versionTitle, MB_OK | MB_ICONERROR);
            return 1;
        }
        wm::App app(instance);
        return app.run();
    } catch (...) {
        MessageBoxW(nullptr, L"Window Magnet を開始できませんでした。", wm::versionTitle, MB_OK | MB_ICONERROR);
        return 1;
    }
}
