#include "app.hpp"
#include <commctrl.h>
#include <commdlg.h>
#include <windowsx.h>
#include <algorithm>
#include <array>
#include <cwchar>

namespace wm {
namespace {
struct Numeric {
    int label, slider, edit, minimum;
    const wchar_t* name;
};
constexpr Numeric controls[]{
    {IDC_RANGE_LABEL, IDC_RANGE_SLIDER, IDC_RANGE, 1, L"磁性範囲"},
    {IDC_ATTRACTION_LABEL, IDC_ATTRACTION_SLIDER, IDC_ATTRACTION, 0, L"吸着力"},
    {IDC_REPULSION_LABEL, IDC_REPULSION_SLIDER, IDC_REPULSION, 0, L"反発力"},
    {IDC_SPEED_LABEL, IDC_SPEED_SLIDER, IDC_SPEED, 0, L"高速移動判定閾値"}
};
bool checked(HWND dialog, int id) { return IsDlgButtonChecked(dialog, id) == BST_CHECKED; }
void check(HWND dialog, int id, bool value) {
    CheckDlgButton(dialog, id, value ? BST_CHECKED : BST_UNCHECKED);
}
int readNumber(HWND dialog, const Numeric& numeric) {
    wchar_t text[8]{};
    const int length = GetDlgItemTextW(dialog, numeric.edit, text, ARRAYSIZE(text));
    if (!length) return -1;
    int value = 0;
    for (int i = 0; i < length; ++i) {
        if (text[i] < L'0' || text[i] > L'9') return -1;
        value = value * 10 + (text[i] - L'0');
        if (value > 100) return -1;
    }
    return value >= numeric.minimum ? value : -1;
}

void center(HWND hwnd) {
    POINT point{};
    GetCursorPos(&point);
    MONITORINFO info{sizeof(info)};
    RECT rect{};
    if (!GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST), &info) ||
        !GetWindowRect(hwnd, &rect)) return;
    const long width = rect.right - rect.left, height = rect.bottom - rect.top;
    const long x = info.rcWork.left + std::max(0L, (info.rcWork.right - info.rcWork.left - width) / 2);
    const long y = info.rcWork.top + std::max(0L, (info.rcWork.bottom - info.rcWork.top - height) / 2);
    SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSIZE);
}
}

void App::configure(bool exclusions) {
    if (!dialog_) {
        draft_ = settings_;
        autoStartTouched_ = false;
        dialog_ = CreateDialogParamW(instance_, MAKEINTRESOURCEW(IDD_SETTINGS), nullptr,
                                      SettingsProcedure, reinterpret_cast<LPARAM>(this));
        if (!dialog_) {
            report(nullptr, L"設定画面を開けませんでした。", GetLastError());
            return;
        }
        center(dialog_);
    }
    ShowWindow(dialog_, SW_SHOWNORMAL);
    SetForegroundWindow(dialog_);
    if (exclusions) {
        const auto field = GetDlgItem(dialog_, IDC_EXE);
        SetFocus(field);
        settingsLayout_.reveal(field);
    }
}

bool App::fontShortcut(const MSG& msg, HWND window) {
    if (msg.hwnd != window && !IsChild(window, msg.hwnd)) return false;
    if (msg.message == WM_KEYUP && msg.wParam == VK_CONTROL) {
        wheelDelta_ = 0;
        return false;
    }
    if (GetForegroundWindow() != window) return false;
    if (msg.message == WM_MOUSEWHEEL) return zoomWheel(window, msg.wParam);
    if (msg.message != WM_KEYDOWN || GetKeyState(VK_CONTROL) >= 0 || GetKeyState(VK_MENU) < 0) return false;
    const int points = dialog_ ? draft_.fontSizePt : aboutPoints_;
    const UINT key = static_cast<UINT>(msg.wParam);
    if (key == '0' || key == VK_NUMPAD0) { changeFont(window, fontDefault); return true; }
    if (key == VK_ADD || key == VK_SUBTRACT) {
        changeFont(window, points + (key == VK_ADD ? 1 : -1));
        return true;
    }
    BYTE keys[256]{};
    wchar_t characters[8]{};
    if (GetKeyboardState(keys)) {
        constexpr unsigned excluded[]{VK_CONTROL, VK_LCONTROL, VK_RCONTROL, VK_MENU, VK_LMENU, VK_RMENU};
        for (const auto index : excluded) keys[index] = 0;
        const HKL layout = GetKeyboardLayout(0);
        const UINT scan = static_cast<UINT>((msg.lParam >> 16) & 0xff);
        if (ToUnicodeEx(key, scan, keys, characters, ARRAYSIZE(characters), 4, layout) == 1) {
            if (characters[0] == L'+' || characters[0] == L'-' ||
                (key == VK_OEM_PLUS && characters[0] == L'=')) {
                changeFont(window, points + (characters[0] == L'-' ? -1 : 1));
                return true;
            }
        }
    }
    return false;
}

bool App::zoomWheel(HWND window, WPARAM value) {
    if (!(GET_KEYSTATE_WPARAM(value) & MK_CONTROL) || GetForegroundWindow() != window) {
        if (wheelWindow_ == window) wheelDelta_ = 0;
        return false;
    }
    if (wheelWindow_ != window) {
        wheelWindow_ = window;
        wheelDelta_ = 0;
    }
    wheelDelta_ += GET_WHEEL_DELTA_WPARAM(value);
    const int steps = wheelDelta_ / WHEEL_DELTA;
    wheelDelta_ %= WHEEL_DELTA;
    if (steps) changeFont(window, (dialog_ ? draft_.fontSizePt : aboutPoints_) + steps);
    return true;
}

void App::fontHint(int points) {
    wchar_t text[96]{};
    swprintf_s(text, L"文字サイズ %d pt  Ctrl＋＋／－／0・Ctrl＋ホイール", points);
    SetDlgItemTextW(dialog_, IDC_FONT_HINT, text);
}

void App::changeFont(HWND window, int value) {
    const int points = std::clamp(value, fontMin, fontMax);
    if (dialog_) {
        if (points == draft_.fontSizePt) return;
        fontHint(points);
        if (!settingsLayout_.fit(points, GetDpiForWindow(dialog_))) {
            fontHint(draft_.fontSizePt);
            return;
        }
        draft_.fontSizePt = points;
    }
    if (about_ && (window == about_ || dialog_) && aboutLayout_.fit(points, GetDpiForWindow(about_)))
        aboutPoints_ = points;
}

void App::about() {
    if (!about_) {
        aboutPoints_ = dialog_ ? draft_.fontSizePt : settings_.fontSizePt;
        about_ = CreateDialogParamW(instance_, MAKEINTRESOURCEW(IDD_ABOUT), sink_,
                                    AboutProcedure, reinterpret_cast<LPARAM>(this));
        if (!about_) return;
        center(about_);
    }
    ShowWindow(about_, SW_SHOWNORMAL);
    SetForegroundWindow(about_);
}

INT_PTR CALLBACK App::AboutProcedure(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    auto* self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    if (message == WM_INITDIALOG) {
        self = reinterpret_cast<App*>(l);
        SetWindowLongPtrW(hwnd, DWLP_USER, reinterpret_cast<LONG_PTR>(self));
        self->about_ = hwnd;
    }
    if (!self) return FALSE;
    auto& layout = self->aboutLayout_;
    try {
        switch (message) {
        case WM_INITDIALOG:
            if (layout.attach(hwnd)) layout.fit(self->aboutPoints_, GetDpiForWindow(hwnd));
            return TRUE;
        case WM_DPICHANGED:
            layout.fit(self->aboutPoints_, HIWORD(w), reinterpret_cast<const RECT*>(l));
            return TRUE;
        case WM_HSCROLL:
        case WM_VSCROLL:
            if (!l) layout.scroll(message == WM_HSCROLL ? SB_HORZ : SB_VERT, LOWORD(w));
            return TRUE;
        case WM_MOUSEWHEEL:
            return self->zoomWheel(hwnd, w) || layout.wheel(w);
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return TRUE;
        case WM_COMMAND:
            if (LOWORD(w) == IDOK || LOWORD(w) == IDCANCEL) { DestroyWindow(hwnd); return TRUE; }
            break;
        case WM_NCDESTROY:
            layout.clear();
            self->about_ = nullptr;
            if (self->wheelWindow_ == hwnd) self->wheelWindow_ = nullptr;
            return FALSE;
        default:
            break;
        }
    } catch (...) {
        return FALSE;
    }
    return FALSE;
}

INT_PTR CALLBACK App::SettingsProcedure(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    auto* self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    if (message == WM_INITDIALOG) {
        self = reinterpret_cast<App*>(l);
        SetWindowLongPtrW(hwnd, DWLP_USER, reinterpret_cast<LONG_PTR>(self));
        self->dialog_ = hwnd;
    }
    if (!self) return FALSE;
    try { return self->dialogMessage(message, w, l); }
    catch (...) {
        self->report(hwnd, L"設定を処理できませんでした。", ERROR_OUTOFMEMORY);
        return TRUE;
    }
}

INT_PTR App::dialogMessage(UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_INITDIALOG: {
        SendMessageW(dialog_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(on_));
        SendMessageW(dialog_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(on_));
        constexpr const wchar_t* modifiers[]{L"Shift", L"Ctrl", L"Alt", L"使用しない"};
        for (const auto item : modifiers)
            SendDlgItemMessageW(dialog_, IDC_MODIFIER, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item));
        SendDlgItemMessageW(dialog_, IDC_EXE, EM_SETLIMITTEXT, 255, 0);
        for (const auto& field : controls) {
            SendDlgItemMessageW(dialog_, field.edit, EM_SETLIMITTEXT, 6, 0);
            SendDlgItemMessageW(dialog_, field.slider, TBM_SETRANGE, TRUE, MAKELPARAM(field.minimum, 100));
            SendDlgItemMessageW(dialog_, field.slider, TBM_SETLINESIZE, 0, 1);
            SendDlgItemMessageW(dialog_, field.slider, TBM_SETPAGESIZE, 0, 10);
        }
        fillDialog();
        fontHint(draft_.fontSizePt);
        if (settingsLayout_.attach(dialog_)) settingsLayout_.fit(draft_.fontSizePt, GetDpiForWindow(dialog_));
        return TRUE;
    }
    case WM_DPICHANGED:
        settingsLayout_.fit(draft_.fontSizePt, HIWORD(w), reinterpret_cast<const RECT*>(l));
        return TRUE;
    case WM_SETTINGCHANGE:
        settingsLayout_.fit(draft_.fontSizePt, GetDpiForWindow(dialog_));
        break;
    case WM_VSCROLL:
        if (!l) settingsLayout_.scroll(SB_VERT, LOWORD(w));
        return TRUE;
    case WM_MOUSEWHEEL:
        return zoomWheel(dialog_, w) || settingsLayout_.wheel(w);
    case WM_CLOSE:
        DestroyWindow(dialog_);
        return TRUE;
    case WM_NCDESTROY:
        settingsLayout_.clear();
        if (wheelWindow_ == dialog_) wheelWindow_ = nullptr;
        dialog_ = nullptr;
        if (about_ && aboutLayout_.fit(settings_.fontSizePt, GetDpiForWindow(about_)))
            aboutPoints_ = settings_.fontSizePt;
        return FALSE;
    case WM_HSCROLL:
        if (!l) { settingsLayout_.scroll(SB_HORZ, LOWORD(w)); return TRUE; }
        if (!filling_) for (const auto& field : controls) {
            if (reinterpret_cast<HWND>(l) != GetDlgItem(dialog_, field.slider)) continue;
            const auto value = SendDlgItemMessageW(dialog_, field.slider, TBM_GETPOS, 0, 0);
            SetDlgItemInt(dialog_, field.edit, static_cast<UINT>(value), FALSE);
            return TRUE;
        }
        break;
    case WM_COMMAND: {
        const auto id = LOWORD(w);
        if (HIWORD(w) == EN_CHANGE && !filling_) {
            for (const auto& field : controls) if (id == field.edit) {
                const int value = readNumber(dialog_, field);
                if (value >= 0) SendDlgItemMessageW(dialog_, field.slider, TBM_SETPOS, TRUE, value);
                showDistances();
                return TRUE;
            }
        }
        if (id == IDC_EXCLUSIONS && HIWORD(w) == LBN_SELCHANGE) {
            setControlState();
            return TRUE;
        }
        if (HIWORD(w) != BN_CLICKED || filling_) break;
        switch (id) {
        case IDOK:
        case IDC_APPLY:
            if (readDialog() && apply(draft_, autoStartTouched_ || draft_.autoStart != settings_.autoStart, dialog_)) {
                autoStartTouched_ = false;
                if (id == IDOK) DestroyWindow(dialog_);
            }
            return TRUE;
        case IDCANCEL:
            DestroyWindow(dialog_);
            return TRUE;
        case IDC_DEFAULTS: {
            changeFont(dialog_, fontDefault);
            const int appliedFont = draft_.fontSizePt;
            draft_ = Settings{};
            draft_.fontSizePt = appliedFont;
            draft_.firstRun = false;
            autoStartTouched_ = (settings_.autoStart != draft_.autoStart);
            fillDialog();
            return TRUE;
        }
        case IDC_ENABLED:
        case IDC_FAST:
            setControlState();
            return TRUE;
        case IDC_DISABLE_REPULSION:
            if (checked(dialog_, IDC_DISABLE_REPULSION) && readNumber(dialog_, controls[2]) < 0) {
                const auto lastValid = SendDlgItemMessageW(dialog_, IDC_REPULSION_SLIDER, TBM_GETPOS, 0, 0);
                SetDlgItemInt(dialog_, IDC_REPULSION, static_cast<UINT>(lastValid), FALSE);
            }
            setControlState();
            showDistances();
            return TRUE;
        case IDC_AUTOSTART:
            autoStartTouched_ = true;
            return TRUE;
        case IDC_ADD: {
            wchar_t name[256]{};
            GetDlgItemTextW(dialog_, IDC_EXE, name, ARRAYSIZE(name));
            includeExe(name);
            return TRUE;
        }
        case IDC_BROWSE:
            browse();
            return TRUE;
        case IDC_REMOVE: {
            const auto selection = SendDlgItemMessageW(dialog_, IDC_EXCLUSIONS, LB_GETCURSEL, 0, 0);
            if (selection >= 0 && static_cast<size_t>(selection) < draft_.exclusions.size()) {
                draft_.exclusions.erase(draft_.exclusions.begin() + selection);
                updateList();
            }
            return TRUE;
        }
        default:
            break;
        }
        break;
    }
    default:
        break;
    }
    return FALSE;
}

void App::fillDialog() {
    filling_ = true;
    check(dialog_, IDC_ENABLED, draft_.enabled);
    check(dialog_, IDC_AUTOSTART, draft_.autoStart);
    check(dialog_, IDC_SCREEN, draft_.magnet.screen);
    check(dialog_, IDC_OUTER, draft_.magnet.outer);
    check(dialog_, IDC_INNER, draft_.magnet.inner);
    check(dialog_, IDC_CORNERS, draft_.magnet.corners);
    check(dialog_, IDC_MOVE, draft_.moves);
    check(dialog_, IDC_RESIZE, draft_.resizes);
    check(dialog_, IDC_FAST, draft_.fast);
    check(dialog_, IDC_DISABLE_REPULSION, draft_.magnet.disableRepulsion);
    SendDlgItemMessageW(dialog_, IDC_MODIFIER, CB_SETCURSEL, static_cast<WPARAM>(draft_.modifier), 0);
    const int values[]{draft_.magnet.range, draft_.magnet.attraction, draft_.magnet.repulsion, draft_.speed};
    for (size_t i = 0; i < std::size(controls); ++i) {
        SendDlgItemMessageW(dialog_, controls[i].slider, TBM_SETPOS, TRUE, values[i]);
        SetDlgItemInt(dialog_, controls[i].edit, static_cast<UINT>(values[i]), FALSE);
    }
    SetDlgItemTextW(dialog_, IDC_EXE, L"");
    updateList();
    showDistances();
    filling_ = false;
}

void App::setControlState() {
    const auto enable = [this](int id, bool value) { EnableWindow(GetDlgItem(dialog_, id), value); };
    const bool active = checked(dialog_, IDC_ENABLED);
    constexpr int dependent[]{IDC_SCREEN, IDC_OUTER, IDC_INNER, IDC_CORNERS, IDC_MOVE, IDC_RESIZE,
        IDC_MODIFIER, IDC_MODIFIER_LABEL, IDC_FAST, IDC_DISTANCE, IDC_DISABLE_REPULSION};
    for (const int id : dependent) enable(id, active);
    for (const auto& field : controls) {
        const bool enabled = active && (field.edit != IDC_SPEED || checked(dialog_, IDC_FAST)) &&
            (field.edit != IDC_REPULSION || !checked(dialog_, IDC_DISABLE_REPULSION));
        enable(field.label, enabled);
        enable(field.slider, enabled);
        enable(field.edit, enabled);
    }
    enable(IDC_REMOVE, SendDlgItemMessageW(dialog_, IDC_EXCLUSIONS, LB_GETCURSEL, 0, 0) >= 0);
}

void App::showDistances() {
    const int range = readNumber(dialog_, controls[0]), attraction = readNumber(dialog_, controls[1]),
        repulsion = checked(dialog_, IDC_DISABLE_REPULSION) ? 0 : readNumber(dialog_, controls[2]),
        speed = readNumber(dialog_, controls[3]);
    wchar_t value[128]{};
    if (range >= 0 && attraction >= 0 && repulsion >= 0 && speed >= 0) {
        swprintf_s(value, L"吸着開始 %d px    反発抵抗 %d px    高速移動 %d px/秒",
            distance(range, attraction), distance(range, repulsion), 200 + 18 * speed);
    }
    SetDlgItemTextW(dialog_, IDC_DISTANCE, value);
}

bool App::readDialog() {
    const int applied[]{settings_.magnet.range, settings_.magnet.attraction, settings_.magnet.repulsion,
                        settings_.speed};
    int values[4]{};
    for (size_t i = 0; i < std::size(controls); ++i) {
        const auto& field = controls[i];
        values[i] = readNumber(dialog_, field);
        if (values[i] >= 0) continue;
        const auto edit = GetDlgItem(dialog_, field.edit);
        if (!IsWindowEnabled(edit)) {
            values[i] = field.edit == IDC_REPULSION && checked(dialog_, IDC_DISABLE_REPULSION)
                ? static_cast<int>(SendDlgItemMessageW(dialog_, field.slider, TBM_GETPOS, 0, 0)) : applied[i];
            SetDlgItemInt(dialog_, field.edit, static_cast<UINT>(values[i]), FALSE);
            continue;
        }
        wchar_t text[128]{};
        swprintf_s(text, L"%sには %d～100 の整数を入力してください。", field.name, field.minimum);
        MessageBoxW(dialog_, text, versionTitle, MB_OK | MB_ICONWARNING);
        SetFocus(edit);
        SendMessageW(edit, EM_SETSEL, 0, -1);
        return false;
    }
    draft_.enabled = checked(dialog_, IDC_ENABLED);
    draft_.autoStart = checked(dialog_, IDC_AUTOSTART);
    draft_.firstRun = false;
    draft_.magnet = {values[0], values[1], values[2], checked(dialog_, IDC_SCREEN),
        checked(dialog_, IDC_OUTER), checked(dialog_, IDC_INNER), checked(dialog_, IDC_CORNERS), checked(dialog_, IDC_DISABLE_REPULSION)};
    draft_.speed = values[3];
    draft_.fast = checked(dialog_, IDC_FAST);
    draft_.moves = checked(dialog_, IDC_MOVE);
    draft_.resizes = checked(dialog_, IDC_RESIZE);
    const auto selection = SendDlgItemMessageW(dialog_, IDC_MODIFIER, CB_GETCURSEL, 0, 0);
    draft_.modifier = selection >= 0 && selection <= 3 ? static_cast<Modifier>(selection) : Modifier::shift;
    return true;
}

void App::updateList() {
    const HWND list = GetDlgItem(dialog_, IDC_EXCLUSIONS);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    HDC dc = GetDC(list);
    const auto font = reinterpret_cast<HGDIOBJ>(SendMessageW(list, WM_GETFONT, 0, 0));
    const auto previous = dc && font ? SelectObject(dc, font) : nullptr;
    long width = 0;
    for (const auto& name : draft_.exclusions) {
        SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
        SIZE size{};
        if (dc && GetTextExtentPoint32W(dc, name.c_str(), static_cast<int>(name.size()), &size))
            width = std::max(width, size.cx);
    }
    if (previous) SelectObject(dc, previous);
    if (dc) ReleaseDC(list, dc);
    SendMessageW(list, LB_SETHORIZONTALEXTENT, width ? width + 8 : 0, 0);
    setControlState();
}

void App::includeExe(std::wstring_view name) {
    if (!appendExclusion(draft_, name)) {
        const auto text = isExcluded(draft_, name) ? L"この EXE はすでに登録されています。"
            : L"登録できません。拡張子 .exe を含む実行ファイル名を指定してください。";
        MessageBoxW(dialog_, text, versionTitle, MB_OK | MB_ICONWARNING);
        return;
    }
    SetDlgItemTextW(dialog_, IDC_EXE, L"");
    updateList();
    SendDlgItemMessageW(dialog_, IDC_EXCLUSIONS, LB_SETCURSEL, draft_.exclusions.size() - 1, 0);
    setControlState();
}

void App::browse() {
    std::array<wchar_t, 32768> path{};
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner = dialog_;
    dialog.lpstrFilter = L"実行ファイル (*.exe)\0*.exe\0";
    dialog.lpstrFile = path.data();
    dialog.nMaxFile = static_cast<DWORD>(path.size());
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR |
                   OFN_HIDEREADONLY | OFN_DONTADDTORECENT;
    dialog.lpstrTitle = L"除外する実行ファイルを選択";
    if (GetOpenFileNameW(&dialog)) includeExe(path.data() + dialog.nFileOffset);
    else if (const auto error = CommDlgExtendedError()) report(dialog_, L"ファイルを選択できませんでした。", error);
}
}
