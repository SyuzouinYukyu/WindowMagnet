#include "desktop.hpp"
#include <dwmapi.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <new>

namespace wm {
namespace {
Desktop* desktop{};

Rect rectFrom(RECT r) { return {r.left, r.top, r.right, r.bottom}; }

bool valid(Rect r) { return r.width() > 0 && r.height() > 0; }
bool contains(Rect outer, Rect inner) {
    return outer.left <= inner.left && outer.top <= inner.top &&
           outer.right >= inner.right && outer.bottom >= inner.bottom;
}

class Handle {
public:
    explicit Handle(HANDLE h) : value(h) {}
    ~Handle() { if (value) CloseHandle(value); }
    HANDLE value;
};

WindowAccess access(HANDLE token) {
    alignas(TOKEN_MANDATORY_LABEL) std::array<BYTE, 128> buffer{};
    DWORD size{};
    if (!GetTokenInformation(token, TokenIntegrityLevel, buffer.data(),
                             static_cast<DWORD>(buffer.size()), &size)) return {};
    const auto sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer.data())->Label.Sid;
    if (!IsValidSid(sid)) return {};
    const auto count = *GetSidSubAuthorityCount(sid);
    if (!count) return {};
    TOKEN_ELEVATION elevation{};
    if (!GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size)) return {};
    return {*GetSidSubAuthority(sid, count - 1), elevation.TokenIsElevated != 0};
}

bool tokenUser(HANDLE token, void* sid) {
    alignas(TOKEN_USER) std::array<BYTE, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> buffer{};
    DWORD size{};
    if (!GetTokenInformation(token, TokenUser, buffer.data(),
                             static_cast<DWORD>(buffer.size()), &size)) return false;
    return CopySid(SECURITY_MAX_SID_SIZE, sid,
        reinterpret_cast<const TOKEN_USER*>(buffer.data())->User.Sid) != FALSE;
}

bool basic(HWND hwnd, DWORD thread, DWORD pid) {
    DWORD actualPid{};
    return hwnd && GetWindowThreadProcessId(hwnd, &actualPid) == thread && actualPid == pid &&
        IsWindowVisible(hwnd) && !IsIconic(hwnd) && !IsZoomed(hwnd) &&
        GetAncestor(hwnd, GA_ROOT) == hwnd;
}

bool geometry(HWND hwnd, Rect& outer, Rect& visible) {
    RECT native{}, frame{};
    DWORD cloaked = 0;
    if (!GetWindowRect(hwnd, &native) ||
        FAILED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) || cloaked ||
        FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))) return false;
    outer = rectFrom(native);
    visible = rectFrom(frame);
    if (!valid(outer) || !valid(visible) || !contains(outer, visible)) return false;
    MONITORINFO info{sizeof(info)};
    return GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info) &&
           !contains(visible, rectFrom(info.rcMonitor));
}

Rect margins(Rect outer, Rect visible) {
    return {visible.left - outer.left, visible.top - outer.top,
            outer.right - visible.right, outer.bottom - visible.bottom};
}
Rect inset(Rect outer, Rect offset) {
    return {outer.left + offset.left, outer.top + offset.top,
            outer.right - offset.right, outer.bottom - offset.bottom};
}
Rect outset(Rect visible, Rect offset) {
    return {visible.left - offset.left, visible.top - offset.top,
            visible.right + offset.right, visible.bottom + offset.bottom};
}

LONGLONG counter() {
    LARGE_INTEGER result{};
    QueryPerformanceCounter(&result);
    return result.QuadPart;
}
bool held(int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; }
bool dragHeld(int button) { return !held(VK_ESCAPE) && held(button); }
bool samePoint(POINT a, POINT b) { return a.x == b.x && a.y == b.y; }
bool lastInput(DWORD& stamp) {
    LASTINPUTINFO info{sizeof(info)};
    if (!GetLastInputInfo(&info)) return false;
    stamp = info.dwTime;
    return true;
}
bool modifierHeld(Modifier modifier) {
    constexpr int keys[]{VK_SHIFT, VK_CONTROL, VK_MENU, 0};
    const int key = keys[static_cast<unsigned>(modifier)];
    return key && held(key);
}
bool systemDrag(HWND hwnd, DWORD thread) {
    GUITHREADINFO info{sizeof(info)};
    if (!GetGUIThreadInfo(thread, &info) || !(info.flags & GUI_INMOVESIZE)) return false;
    if (info.hwndMoveSize) return GetAncestor(info.hwndMoveSize, GA_ROOT) == hwnd;
    if (info.hwndCapture) return GetAncestor(info.hwndCapture, GA_ROOT) == hwnd;
    return info.hwndActive == hwnd;
}
bool nativeDragEnded(DWORD thread) {
    GUITHREADINFO info{sizeof(info)};
    constexpr DWORD busy = GUI_INMOVESIZE | GUI_INMENUMODE | GUI_SYSTEMMENUMODE | GUI_POPUPMENUMODE;
    return GetGUIThreadInfo(thread, &info) && !(info.flags & busy) && !info.hwndCapture;
}

unsigned resizeEdges(DWORD_PTR hit) {
    switch (hit) {
    case HTLEFT: return left;
    case HTTOP: return top;
    case HTRIGHT: return right;
    case HTBOTTOM: return bottom;
    case HTTOPLEFT: return top | left;
    case HTTOPRIGHT: return top | right;
    case HTBOTTOMLEFT: return bottom | left;
    case HTBOTTOMRIGHT: return bottom | right;
    default: return 0;
    }
}

UINT sizingCommand(unsigned edges) {
    switch (edges) {
    case left: return WMSZ_LEFT;
    case top: return WMSZ_TOP;
    case right: return WMSZ_RIGHT;
    case bottom: return WMSZ_BOTTOM;
    case left | top: return WMSZ_TOPLEFT;
    case right | top: return WMSZ_TOPRIGHT;
    case left | bottom: return WMSZ_BOTTOMLEFT;
    case right | bottom: return WMSZ_BOTTOMRIGHT;
    default: return 0;
    }
}

constexpr UINT boundedSend = SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT;

bool acceptedResize(HWND hwnd, Rect proposed, unsigned edges, UINT dpi, const auto& stillCurrent) {
    const auto awareness = GetAwarenessFromDpiAwarenessContext(GetWindowDpiAwarenessContext(hwnd));
    if (awareness != DPI_AWARENESS_PER_MONITOR_AWARE) {
        POINT first{proposed.left, proposed.top}, last{proposed.right, proposed.bottom};
        if (!PhysicalToLogicalPointForPerMonitorDPI(hwnd, &first) ||
            !PhysicalToLogicalPointForPerMonitorDPI(hwnd, &last) ||
            first.x != proposed.left || first.y != proposed.top ||
            last.x != proposed.right || last.y != proposed.bottom) return false;
    }
    DWORD_PTR result{};
    MINMAXINFO limits{};
    limits.ptMinTrackSize = {GetSystemMetricsForDpi(SM_CXMINTRACK, dpi),
                            GetSystemMetricsForDpi(SM_CYMINTRACK, dpi)};
    limits.ptMaxTrackSize = {GetSystemMetricsForDpi(SM_CXMAXTRACK, dpi),
                            GetSystemMetricsForDpi(SM_CYMAXTRACK, dpi)};
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
    limits.ptMaxSize = {monitor.rcWork.right - monitor.rcWork.left, monitor.rcWork.bottom - monitor.rcWork.top};
    limits.ptMaxPosition = {monitor.rcWork.left - monitor.rcMonitor.left, monitor.rcWork.top - monitor.rcMonitor.top};
    if (!SendMessageTimeoutW(hwnd, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&limits),
                             boundedSend, 15, &result)) return false;
    if (proposed.width() < limits.ptMinTrackSize.x || proposed.width() > limits.ptMaxTrackSize.x ||
        proposed.height() < limits.ptMinTrackSize.y || proposed.height() > limits.ptMaxTrackSize.y) return false;

    RECT preview{proposed.left, proposed.top, proposed.right, proposed.bottom};
    // Preview the standard system message. Changes made by the target veto this proposal.
    return stillCurrent() && SendMessageTimeoutW(hwnd, WM_SIZING, sizingCommand(edges),
        reinterpret_cast<LPARAM>(&preview), boundedSend, 15, &result) &&
        rectFrom(preview) == proposed;
}

bool opposingSidesFixed(Rect target, Rect anchor, unsigned sizing) {
    return ((sizing & left) || target.left == anchor.left) &&
           ((sizing & top) || target.top == anchor.top) &&
           ((sizing & right) || target.right == anchor.right) &&
           ((sizing & bottom) || target.bottom == anchor.bottom);
}

DWORD appProcess(HWND hwnd, DWORD fallback, const wchar_t* className) {
    if (!sameName(className, L"ApplicationFrameWindow")) return fallback;
    DWORD actual = 0;
    EnumChildWindows(hwnd, [](HWND child, LPARAM parameter) -> BOOL {
        wchar_t name[64]{};
        if (!GetClassNameW(child, name, ARRAYSIZE(name)) || !sameName(name, L"Windows.UI.Core.CoreWindow"))
            return TRUE;
        auto& result = *reinterpret_cast<DWORD*>(parameter);
        GetWindowThreadProcessId(child, &result);
        return FALSE;
    }, reinterpret_cast<LPARAM>(&actual));
    return actual;
}
}

struct Desktop::Position {
    enum class Result { waiting, rejected, applied };
    Window target;
    Anchors anchors{};
    Rect before{}, desired{}, frameMargin{};
    POINT point{};
    UINT_PTR session{};
    unsigned edges{};
    UINT dpi{};
    DWORD deadline{}, inputStamp{};
    int button{};
    Modifier modifier{};
    bool final{}, modified{};
    std::atomic_bool revoked{};
    std::atomic<Result> result{Result::waiting};

    static bool identity(const Window& w) {
        if (!basic(w.handle, w.thread, w.process) ||
            GetClassLongPtrW(w.handle, GCW_ATOM) != w.windowClass) return false;
        if (w.application == w.process) return true;
        wchar_t name[96]{};
        return GetClassNameW(w.handle, name, ARRAYSIZE(name)) &&
            appProcess(w.handle, w.process, name) == w.application;
    }

    bool current() const {
        const auto hwnd = target.handle;
        const auto foreground = GetForegroundWindow();
        RECT bounds{};
        POINT cursor{};
        DWORD input{};
        if (revoked || eventAtOrAfter(GetTickCount(), deadline) ||
            !foreground || GetAncestor(foreground, GA_ROOT) != hwnd ||
            !identity(target) || IsHungAppWindow(hwnd) ||
            GetDpiForWindow(hwnd) != dpi ||
            !(final ? nativeDragEnded(target.thread) : systemDrag(hwnd, target.thread)) ||
            !GetWindowRect(hwnd, &bounds) || rectFrom(bounds) != before ||
            !GetCursorPos(&cursor) || !samePoint(cursor, point) ||
            (final && (!lastInput(input) || input != inputStamp))) return false;
        return !held(VK_ESCAPE) && held(button) != final && modifierHeld(modifier) == modified;
    }

    bool anchorGeometry() const {
        for (const auto& anchor : anchors) {
            if (!anchor.surface.id) continue;
            if (anchor.window.handle) {
                Rect outer{}, visible{};
                const auto& w = anchor.window;
                if (!identity(w) || !geometry(w.handle, outer, visible) ||
                    visible != anchor.surface.rect) return false;
            } else {
                MONITORINFO info{sizeof(info)};
                if (!GetMonitorInfoW(reinterpret_cast<HMONITOR>(anchor.surface.id), &info) ||
                    rectFrom(anchor.surface.kind == Kind::work ? info.rcWork : info.rcMonitor) !=
                        anchor.surface.rect) return false;
            }
        }
        return true;
    }

    bool apply() const {
        if (!current()) return false;
        const auto hwnd = target.handle;
        DWORD_PTR response{};
        if (edges ? !acceptedResize(hwnd, desired, edges, dpi, [this] { return current(); }) :
            !SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, boundedSend, 12, &response)) return false;
        if (final) {
            Rect outer{}, visible{};
            if (!geometry(hwnd, outer, visible) || outer != before ||
                margins(outer, visible) != frameMargin || !anchorGeometry()) return false;
        }
        if (!current()) return false;
        constexpr UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_DEFERERASE;
        RECT actual{};
        // No queued USER32 request. Only this worker can wait on the foreign window.
        return !revoked && !eventAtOrAfter(GetTickCount(), deadline) &&
            SetWindowPos(hwnd, nullptr, desired.left, desired.top, desired.width(), desired.height(),
            flags | (edges ? 0u : SWP_NOSIZE)) &&
            GetWindowRect(hwnd, &actual) && rectFrom(actual) == desired;
    }

    static void CALLBACK run(PTP_CALLBACK_INSTANCE, void* context) noexcept {
        std::unique_ptr<std::shared_ptr<Position>> owner(static_cast<std::shared_ptr<Position>*>(context));
        auto& job = **owner;
        job.result = job.apply() ? Result::applied : Result::rejected;
    }
};

Desktop::~Desktop() {
    cancel();
    if (lifecycle_) UnhookWinEvent(lifecycle_);
    if (desktops_) desktops_->Release();
    if (desktop == this) desktop = nullptr;
}

bool Desktop::attach(HWND sink, const Settings& settings) {
    sink_ = sink;
    settings_ = &settings;
    ownPid_ = GetCurrentProcessId();
    HANDLE raw{};
    if (!ProcessIdToSessionId(ownPid_, &ownSession_) ||
        !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
    Handle token(raw);
    ownAccess_ = access(token.value);
    LARGE_INTEGER frequency{};
    if (!ownAccess_.integrity || !tokenUser(token.value, ownUser_.data()) ||
        !QueryPerformanceFrequency(&frequency)) return false;
    frequency_ = frequency.QuadPart;
    desktop = this;
    lifecycle_ = SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND, nullptr,
        lifecycle, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    return lifecycle_ != nullptr;
}

void CALLBACK Desktop::lifecycle(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG object, LONG child,
                                 DWORD, DWORD time) {
    if (!desktop || !hwnd || object != OBJID_WINDOW || child != CHILDID_SELF) return;
    if (event == EVENT_SYSTEM_MOVESIZESTART && desktop->settings_->enabled) {
        if (desktop->drag_.phase != Phase::dragging && desktop->position_ &&
            eventAtOrAfter(time, desktop->drag_.lastHeldTime)) desktop->position_->revoked = true;
        PostMessageW(desktop->sink_, beginDragMessage, time, reinterpret_cast<LPARAM>(hwnd));
    }
    if (event == EVENT_SYSTEM_MOVESIZEEND) {
        PostMessageW(desktop->sink_, endDragMessage, time, reinterpret_cast<LPARAM>(hwnd));
    }
}

void CALLBACK Desktop::onLocation(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG object, LONG child,
                                  DWORD, DWORD time) {
    if (event != EVENT_OBJECT_LOCATIONCHANGE && event != EVENT_OBJECT_DESTROY &&
        event != EVENT_OBJECT_HIDE) return;
    if (desktop && hook == desktop->location_ && hwnd == desktop->drag_.target.handle &&
        object == OBJID_WINDOW && child == CHILDID_SELF &&
        eventAtOrAfter(time, desktop->drag_.initialTime)) {
        auto& drag = desktop->drag_;
        if (event != EVENT_OBJECT_LOCATIONCHANGE) {
            drag.destroyed = true;
            if (desktop->position_) desktop->position_->revoked = true;
        }
        drag.dirty = true;
        if (!drag.notificationQueued) {
            drag.notificationQueued = PostMessageW(desktop->sink_, dragLocationMessage, drag.session, 0) != FALSE;
        }
    }
}

bool Desktop::currentDesktop(HWND hwnd) const {
    if (!desktops_) return false;
    BOOL here{};
    return SUCCEEDED(desktops_->IsWindowOnCurrentVirtualDesktop(hwnd, &here)) && here;
}

bool Desktop::permitsProcess(HANDLE process, DWORD pid, WindowRole role) const {
    HANDLE raw{};
    DWORD session{};
    if (!process || !ProcessIdToSessionId(pid, &session) || session != ownSession_ ||
        !OpenProcessToken(process, TOKEN_QUERY, &raw)) return false;
    Handle token(raw);
    alignas(SID) std::array<BYTE, SECURITY_MAX_SID_SIZE> user{};
    return tokenUser(token.value, user.data()) &&
        EqualSid(user.data(), const_cast<BYTE*>(ownUser_.data())) &&
        permitsWindow(ownAccess_, access(token.value), role);
}

bool Desktop::describe(HWND hwnd, Window& value, WindowRole role) const {
    const bool operation = role == WindowRole::operation;
    DWORD pid{};
    const auto thread = GetWindowThreadProcessId(hwnd, &pid);
    if (!thread || !pid || pid == ownPid_ || hwnd == GetShellWindow() || hwnd == GetDesktopWindow() ||
        !basic(hwnd, thread, pid)) return false;
    const auto styles = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
    const auto extended = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
    if ((extended & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) ||
        (GetWindow(hwnd, GW_OWNER) && !(extended & WS_EX_APPWINDOW)) ||
        ((styles & WS_POPUP) && !(styles & WS_THICKFRAME) && (styles & WS_CAPTION) != WS_CAPTION))
        return false;
    wchar_t name[96]{};
    if (!GetClassNameW(hwnd, name, ARRAYSIZE(name))) return false;
    constexpr const wchar_t* ignored[]{L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"Progman", L"WorkerW",
        L"#32768", L"tooltips_class32", L"MultitaskingViewFrame", L"Windows.UI.Core.CoreWindow"};
    for (const auto item : ignored) if (sameName(name, item)) return false;
    if (!currentDesktop(hwnd) || (operation && IsHungAppWindow(hwnd))) return false;
    const DWORD application = appProcess(hwnd, pid, name);
    if (!application) return false;
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!permitsProcess(process.value, pid, role)) return false;
    Handle child(application == pid ? nullptr :
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, application));
    if (application != pid && !permitsProcess(child.value, application, role)) return false;
    if (!settings_->exclusions.empty()) {
        std::wstring path(512, L'\0');
        DWORD size = static_cast<DWORD>(path.size());
        HANDLE inspected = application == pid ? process.value : child.value;
        if (!inspected) return false;
        if (!QueryFullProcessImageNameW(inspected, 0, path.data(), &size)) {
            if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return false;
            path.resize(32768);
            size = static_cast<DWORD>(path.size());
            if (!QueryFullProcessImageNameW(inspected, 0, path.data(), &size)) return false;
        }
        path.resize(size);
        const auto slash = path.find_last_of(L"\\/");
        if (isExcluded(*settings_, std::wstring_view(path).substr(slash + 1))) return false;
    }
    const auto windowClass = static_cast<ATOM>(GetClassLongPtrW(hwnd, GCW_ATOM));
    if (!windowClass) return false;
    value = {hwnd, thread, pid, application};
    value.windowClass = windowClass;
    if (refresh(value)) return true;
    if (!operation) return false;
    // WindowRect and the compositor can expose different frames at move start.
    // Keep the session, but the first correction still requires a coherent visible frame.
    RECT native{};
    if (!GetWindowRect(hwnd, &native)) return false;
    value.outer = value.visible = rectFrom(native);
    return valid(value.outer);
}

bool Desktop::refresh(Window& value) const {
    value.good = Position::identity(value) && currentDesktop(value.handle) &&
                 geometry(value.handle, value.outer, value.visible);
    return value.good;
}

BOOL CALLBACK Desktop::enumerateWindow(HWND hwnd, LPARAM parameter) {
    auto& self = *reinterpret_cast<Desktop*>(parameter);
    if (hwnd == self.drag_.target.handle) return TRUE;
    Window candidate;
    try {
        if (self.describe(hwnd, candidate, WindowRole::surface)) self.windows_.push_back(candidate);
    } catch (...) {
        SetLastError(ERROR_OUTOFMEMORY);
        return FALSE;
    }
    return TRUE;
}

BOOL CALLBACK Desktop::enumerateMonitor(HMONITOR handle, HDC, LPRECT, LPARAM parameter) {
    auto& items = *reinterpret_cast<std::vector<Monitor>*>(parameter);
    MONITORINFO info{sizeof(info)};
    if (GetMonitorInfoW(handle, &info)) {
        try {
            items.push_back({handle, rectFrom(info.rcMonitor), rectFrom(info.rcWork)});
        } catch (...) {
            SetLastError(ERROR_OUTOFMEMORY);
            return FALSE;
        }
    }
    return TRUE;
}

void Desktop::begin(HWND hwnd, DWORD eventTime) {
    if (drag_.target.handle && eventAtOrAfter(drag_.initialTime, eventTime)) return;
    const int button = primaryButton(GetSystemMetrics(SM_SWAPBUTTON) != 0);
    if (!settings_->enabled || (!settings_->moves && !settings_->resizes) ||
        (!settings_->magnet.attraction && !settings_->magnet.effectiveRepulsion()) ||
        (!settings_->magnet.screen && !settings_->magnet.outer &&
         !settings_->magnet.inner && !settings_->magnet.corners) || !dragHeld(button)) return;
    const auto foreground = GetForegroundWindow();
    DWORD pid{};
    const auto thread = GetWindowThreadProcessId(hwnd, &pid);
    if (!foreground || GetAncestor(foreground, GA_ROOT) != hwnd ||
        !thread || !basic(hwnd, thread, pid)) return;
    cancel();

    if (!desktops_ && FAILED(CoCreateInstance(CLSID_VirtualDesktopManager, nullptr,
        CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&desktops_)))) return;
    auto& d = drag_;
    POINT cursor{};
    if (!GetCursorPos(&cursor) || !describe(hwnd, d.target, WindowRole::operation) ||
        !dragHeld(button)) { cancel(); return; }
    d.button = button;
    d.initialTime = eventTime;
    d.modifier = modifierHeld(settings_->modifier);
    const RAWINPUTDEVICE mouseInput{1, 2, RIDEV_INPUTSINK, sink_};
    d.rawRegistered = RegisterRawInputDevices(&mouseInput, 1, sizeof(mouseInput)) != FALSE;
    DWORD_PTR hit{};
    // A custom frame or a moving pointer can make the delayed hit-test inconclusive.
    if (cursor.x >= -32768 && cursor.x <= 32767 && cursor.y >= -32768 && cursor.y <= 32767) {
        SendMessageTimeoutW(hwnd, WM_NCHITTEST, 0,
            MAKELPARAM(static_cast<short>(cursor.x), static_cast<short>(cursor.y)),
            boundedSend, 12, &hit);
    }
    d.hintedEdges = resizeEdges(hit);
    d.caption = hit == HTCAPTION;
    d.observed = d.target.outer;
    d.frameMargin = margins(d.target.outer, d.target.visible);
    d.observedMouse = d.mouse = cursor;
    d.dpi = GetDpiForWindow(hwnd);
    BOOL arrange = TRUE;
    SystemParametersInfoW(SPI_GETWINARRANGING, 0, &arrange, 0);
    d.arranging = arrange != FALSE;
    magnet_.reset(d.target.visible);
    speed_.reset();
    if (!EnumDisplayMonitors(nullptr, nullptr, enumerateMonitor, reinterpret_cast<LPARAM>(&monitors_)) ||
        monitors_.empty()) { cancel(); return; }

    location_ = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_LOCATIONCHANGE, nullptr,
        onLocation, d.target.process, d.target.thread, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    d.session = SetTimer(sink_, ++nextSession_, 10, nullptr);
    if (!d.session || !dragHeld(button)) { cancel(); return; }
    d.lastTick = d.loopAt = counter();
}

void Desktop::cancel() {
    if (position_) {
        position_->revoked = true;
        if (position_->result != Position::Result::waiting) position_.reset();
    }
    if (drag_.session) KillTimer(sink_, drag_.session);
    if (drag_.rawRegistered) {
        const RAWINPUTDEVICE mouseInput{1, 2, RIDEV_REMOVE, nullptr};
        RegisterRawInputDevices(&mouseInput, 1, sizeof(mouseInput));
    }
    if (location_) {
        UnhookWinEvent(location_);
        location_ = nullptr;
    }
    drag_ = {};
    magnet_ = {};
    std::vector<Window>().swap(windows_);
    std::vector<Monitor>().swap(monitors_);
    std::vector<Surface>().swap(surfaces_);
    if (desktops_) {
        desktops_->Release();
        desktops_ = nullptr;
    }
}

bool Desktop::screenReserved(POINT point, bool final) const {
    const auto handle = MonitorFromPoint(point, MONITOR_DEFAULTTONULL);
    if (!handle) return true;
    for (const auto& item : monitors_) {
        if (item.handle != handle) continue;
        const auto bounds = item.bounds;
        const int topBand = drag_.arranging ? std::max(8,
            MulDiv(final ? 64 : 10, static_cast<int>(drag_.dpi), 96)) : 2;
        const int sideBand = drag_.arranging ? (final ? 12 : 4) : 2;
        // A shared seam is traversable and has no Window Magnet boundary.
        return point.y - bounds.top < topBand || bounds.bottom - point.y <= 2 ||
               point.x - bounds.left < sideBand || bounds.right - point.x <= sideBand;
    }
    return true;
}

void Desktop::surfaces(Rect raw, POINT point, bool recheck) {
    surfaces_.clear();
    if (settings_->magnet.screen) {
        const auto active = MonitorFromPoint(point, MONITOR_DEFAULTTONULL);
        for (const auto& item : monitors_) {
            if (item.handle != active) continue;
            const auto id = reinterpret_cast<std::uintptr_t>(item.handle);
            unsigned exposed = all;
            const auto r = item.bounds;
            for (const auto& neighbor : monitors_) {
                if (neighbor.handle == active) continue;
                const auto n = neighbor.bounds;
                if (raw.top < n.bottom && n.top < raw.bottom) {
                    if (n.right == r.left) exposed &= ~left;
                    if (n.left == r.right) exposed &= ~right;
                }
                if (raw.left < n.right && n.left < raw.right) {
                    if (n.bottom == r.top) exposed &= ~top;
                    if (n.top == r.bottom) exposed &= ~bottom;
                }
            }
            unsigned work = all;
            if (item.work.left == r.left && !(exposed & left)) work &= ~left;
            if (item.work.top == r.top && !(exposed & top)) work &= ~top;
            if (item.work.right == r.right && !(exposed & right)) work &= ~right;
            if (item.work.bottom == r.bottom && !(exposed & bottom)) work &= ~bottom;
            surfaces_.push_back({item.work, id, Kind::work, work});
            if (item.work != r) surfaces_.push_back({r, id, Kind::screen, exposed});
        }
    }
    const int range = settings_->magnet.range;
    for (auto& target : windows_) {
        RECT latest{};
        if (!basic(target.handle, target.thread, target.process) ||
            !GetWindowRect(target.handle, &latest)) {
            target.good = false;
            continue;
        }
        const auto r = rectFrom(latest);
        if (raw.right + range < r.left || r.right + range < raw.left ||
            raw.bottom + range < r.top || r.bottom + range < raw.top) continue;
        if (recheck || r != target.outer || !target.good) refresh(target);
        if (target.good) surfaces_.push_back({target.visible,
            reinterpret_cast<std::uintptr_t>(target.handle), Kind::outer});
    }
}

Desktop::Anchors Desktop::captureAnchors() const {
    Anchors anchors{};
    const auto guides = magnet_.guides();
    for (size_t i = 0; i < guides.size(); ++i) {
        const auto guide = guides[i];
        if (!guide.id) continue;
        const bool screen = guide.kind == Kind::work || guide.kind == Kind::screen;
        const auto kind = screen ? guide.kind : Kind::outer;
        const auto surface = std::ranges::find_if(surfaces_, [guide, kind](const Surface& item) {
            return item.id == guide.id && item.kind == kind;
        });
        if (surface == surfaces_.end()) return {};
        anchors[i].surface = *surface;
        if (screen) continue;
        const auto hwnd = reinterpret_cast<HWND>(guide.id);
        const auto window = std::ranges::find(windows_, hwnd, &Window::handle);
        if (window == windows_.end() || !window->good) return {};
        anchors[i].window = *window;
    }
    return anchors;
}

bool Desktop::validateAnchors() const {
    for (const auto& anchor : drag_.anchors) {
        if (!anchor.window.handle) continue;
        Window current;
        if (!describe(anchor.window.handle, current, WindowRole::surface) ||
            current.thread != anchor.window.thread || current.process != anchor.window.process ||
            current.application != anchor.window.application || current.windowClass != anchor.window.windowClass ||
            current.visible != anchor.surface.rect) return false;
    }
    return true;
}

bool Desktop::requestPosition(Rect before, Rect desired, POINT pointer, bool final) {
    const auto& d = drag_;
    if (position_ && position_->result == Position::Result::waiting) return false;
    auto job = std::make_shared<Position>();
    job->target = d.target;
    job->before = before;
    job->desired = desired;
    job->frameMargin = d.frameMargin;
    job->point = pointer;
    job->session = d.session;
    job->edges = d.edges;
    job->dpi = d.dpi;
    job->button = d.button;
    job->modifier = settings_->modifier;
    job->modified = d.modifier;
    job->final = final;
    const DWORD now = GetTickCount();
    if (final) {
        if (!withinPositionCommit(now, d.lastHeldTime, d.endTime)) return false;
        job->anchors = d.anchors;
        job->inputStamp = d.inputOnRelease;
        job->deadline = now + std::min(releaseBudget - (now - d.lastHeldTime), endBudget - (now - d.endTime));
    } else {
        job->deadline = now + endBudget;
    }
    auto context = new std::shared_ptr<Position>(job);
    if (!TrySubmitThreadpoolCallback(Position::run, context, nullptr)) {
        delete context;
        return false;
    }
    position_ = std::move(job);
    return true;
}

void Desktop::release(bool fromRaw) {
    auto& d = drag_;
    POINT pointer{};
    if (!d.confirmed || d.destroyed || (!fromRaw && held(d.button)) || held(VK_ESCAPE) ||
        modifierHeld(settings_->modifier) || !settings_->enabled ||
        (position_ && position_->result == Position::Result::waiting) ||
        GetTickCount() - d.lastHeldTime >= releaseBudget || !GetCursorPos(&pointer) ||
        !samePoint(pointer, d.submittedMouse) || screenReserved(pointer, true)) {
        cancel();
        return;
    }
    d.phase = Phase::released;
    d.releaseSeen = GetTickCount();
}

void Desktop::finish() {
    auto& d = drag_;
    const DWORD now = GetTickCount();
    DWORD input{};
    if (!settings_->enabled || d.destroyed || held(VK_ESCAPE) || modifierHeld(settings_->modifier) ||
        now - d.lastHeldTime >= releaseBudget || (d.ended && now - d.endTime >= endBudget)) {
        cancel();
        return;
    }
    if (held(d.button)) {
        // Raw input can precede publication of the asynchronous button state.
        if (d.upSeen || now - d.releaseSeen >= 34) cancel();
        return;
    }
    if (!lastInput(input) || (d.upSeen && input != d.inputOnRelease)) {
        cancel();
        return;
    }
    if (!d.upSeen) {
        d.inputOnRelease = input;
        d.upSeen = true;
    }
    if (d.phase == Phase::committing) {
        if (!position_ || position_->result != Position::Result::waiting) cancel();
        return;
    }
    // Leave one input/timer interval for capture and an immediately following press to settle.
    if (!d.ended || now - d.endTime < 16 || !nativeDragEnded(d.target.thread)) return;

    const auto foreground = GetForegroundWindow();
    Window target;
    POINT pointer{};
    if (!withinPositionCommit(now, d.lastHeldTime, d.endTime) ||
        !foreground || GetAncestor(foreground, GA_ROOT) != d.target.handle ||
        !GetCursorPos(&pointer) || !samePoint(pointer, d.submittedMouse) ||
        screenReserved(pointer, true) || !describe(d.target.handle, target, WindowRole::operation) ||
        target.thread != d.target.thread || target.process != d.target.process ||
        target.application != d.target.application || target.windowClass != d.target.windowClass) {
        cancel();
        return;
    }
    if (!target.good) return; // The compositor may still expose the preceding frame.
    if (target.outer == d.submitted) {
        // MOVESIZEEND can arrive before the native drag's last position update.
        if (now - d.endTime >= 34) cancel();
        return;
    }
    if (target.outer != d.submittedFrom ||
        target.outer != d.observed || GetDpiForWindow(target.handle) != d.dpi ||
        (d.edges ? !settings_->resizes || !opposingSidesFixed(d.submitted, target.outer, d.edges) :
            !settings_->moves || target.outer.width() != d.submitted.width() ||
            target.outer.height() != d.submitted.height()) || !validateAnchors()) {
        cancel();
        return;
    }
    // A stale DWM frame can still fit inside the new native rectangle.
    if (margins(target.outer, target.visible) != d.frameMargin) return;
    d.phase = Phase::committing;
    if (!requestPosition(target.outer, d.submitted, pointer, true)) cancel();
}

void Desktop::tick(UINT_PTR session, bool location) {
    if (!drag_.session || drag_.session != session) return;
    if (location) drag_.notificationQueued = false;
    if (drag_.destroyed || held(VK_ESCAPE)) { cancel(); return; }
    if (drag_.phase == Phase::dragging && !held(drag_.button)) release();
    if (!drag_.session) return;
    if (drag_.phase == Phase::dragging) update();
    else finish();
}

void Desktop::rawMouse(HRAWINPUT input, DWORD time) {
    if (!drag_.session || !eventAtOrAfter(time, drag_.initialTime)) return;
    RAWINPUT raw{};
    UINT size = sizeof(raw);
    if (GetRawInputData(input, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == UINT(-1) ||
        raw.header.dwType != RIM_TYPEMOUSE) return;
    const auto& mouse = raw.data.mouse;
    const auto up = primaryButtonUp(drag_.button);
    if (mouse.usButtonFlags == up) {
        if (drag_.phase == Phase::dragging) release(true);
        return;
    }
    if (drag_.phase == Phase::dragging) {
        if (mouse.usButtonFlags & up) cancel();
        else if (drag_.confirmed && time != drag_.confirmedAt && eventAtOrAfter(time, drag_.confirmedAt) &&
            (mouse.lLastX || mouse.lLastY || mouse.usButtonFlags)) drag_.confirmed = false;
    } else if (eventAtOrAfter(time, drag_.lastHeldTime) &&
        (mouse.lLastX || mouse.lLastY || mouse.usButtonFlags)) {
        cancel();
    }
}

void Desktop::end(HWND hwnd, DWORD time) {
    auto& d = drag_;
    if (d.target.handle != hwnd || !eventAtOrAfter(time, d.initialTime) || d.ended) return;
    if (d.phase == Phase::dragging) release();
    if (!d.session) return;
    d.endTime = time;
    d.ended = true;
    finish();
}

void Desktop::update() {
    auto& d = drag_;
    const auto hwnd = d.target.handle;
    const auto now = counter();
    if (now - d.lastTick < frequency_ / 120) return;
    const auto foreground = GetForegroundWindow();
    if (!settings_->enabled || !basic(hwnd, d.target.thread, d.target.process) ||
        IsHungAppWindow(hwnd) || !foreground || GetAncestor(foreground, GA_ROOT) != hwnd ||
        held(VK_ESCAPE)) { cancel(); return; }
    if (!held(d.button)) { release(); return; }
    d.lastHeldTime = GetTickCount();
    if (!systemDrag(hwnd, d.target.thread)) {
        if (now - d.loopAt > frequency_ / 5) cancel();
        return;
    }
    d.loopAt = now;
    POINT mouse{};
    if (!GetCursorPos(&mouse)) { cancel(); return; }
    const double dt = static_cast<double>(now - d.lastTick) / static_cast<double>(frequency_);
    const LONG dx = mouse.x - d.mouse.x, dy = mouse.y - d.mouse.y;
    if (dx || dy) {
        d.inputDelta = {dx, dy};
        d.inputAt = now;
        d.confirmed = false;
    }
    const bool fast = speed_.update(dx, dy, dt, settings_->speed);
    const bool reserved = screenReserved(mouse);
    const bool modifier = modifierHeld(settings_->modifier);
    const bool modifierPressed = modifier && !d.modifier;
    const bool bypass = (settings_->fast && fast) || modifier || reserved || dt > 0.15;
    if (bypass) d.confirmed = false;
    d.lastTick = now;
    d.mouse = mouse;
    const bool refreshDue = now - d.refreshAt >= frequency_ / 25;
    if (!d.dirty && !position_ && !d.confirming && !dx && !dy && !refreshDue && modifier == d.modifier) return;
    if (!refresh(d.target)) return;
    d.dirty = false;

    const Rect native = d.target.outer;
    const UINT dpi = GetDpiForWindow(hwnd);
    const Rect margin = margins(native, d.target.visible);
    if (position_) {
        const auto result = position_->result.load();
        if (result == Position::Result::waiting) return;
        if (position_->session == d.session) {
            d.wrote = result == Position::Result::applied;
            d.confirming = d.wrote && (d.anchors[0].surface.id || d.anchors[1].surface.id);
        }
        position_.reset();
    }
    if (d.confirming) {
        const bool sameInput = samePoint(mouse, d.submittedMouse) && !bypass;
        if (sameInput && native == d.submitted && margin == d.frameMargin && dpi == d.dpi) {
            d.confirmed = true;
            d.confirmedAt = GetTickCount();
            d.confirming = false;
        } else if (!sameInput || native != d.submitted || dpi != d.dpi) {
            d.confirming = false;
        }
    }
    if (native != d.submitted || margin != d.frameMargin || dpi != d.dpi) d.confirmed = false;
    const bool own = d.wrote && native == d.submitted;
    if (dpi != d.dpi || margin != d.frameMargin) {
        if (!d.marginPending || margin != d.nextMargin || dpi != d.nextDpi) {
            d.marginPending = true;
            d.nextMargin = margin;
            d.nextDpi = dpi;
            return;
        }
        if (own) return;
        d.dpi = dpi;
        d.frameMargin = margin;
        d.observed = native;
        d.observedMouse = mouse;
        d.motionSamples = 0;
        magnet_.reset(d.target.visible);
    }
    d.marginPending = false;
    if (reserved) {
        magnet_.reset(d.target.visible);
        if (!own) {
            d.observed = native;
            d.observedMouse = mouse;
        }
        d.inputAt = 0;
        d.modifier = modifier;
        return;
    }

    const Rect previous = d.observed;
    if (!own && native != previous) {
        const LONG deltaX = mouse.x - d.observedMouse.x, deltaY = mouse.y - d.observedMouse.y;
        const bool recent = d.inputAt && now - d.inputAt <= frequency_ / 12;
        const int inputX = deltaX ? deltaX : (recent ? d.inputDelta.x : 0);
        const int inputY = deltaY ? deltaY : (recent ? d.inputDelta.y : 0);
        const bool resizable = (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME) != 0;
        const auto motion = nativeMotion(previous, native, d.hintedEdges, d.motionSamples ? d.edges : 0,
            resizable, inputX, inputY);
        if (!recent || !motion.valid) {
            // A changed rectangle can precede the next input snapshot or originate in the OS.
            // Only reset after the native change has settled without corroborating mouse input.
            if (!recent) {
                d.observed = native;
                d.observedMouse = mouse;
                d.motionSamples = 0;
                magnet_.reset(d.target.visible);
            }
            return;
        }

        const unsigned edges = motion.edges;
        if (d.motionSamples && ((!d.edges && edges) || (d.edges && !edges))) {
            d.motionSamples = 0;
            magnet_.reset(inset(previous, margin));
        }
        d.edges = edges;
        if (d.motionSamples < 2) ++d.motionSamples;
        d.observed = native;
        d.observedMouse = mouse;
        d.inputAt = 0;
        d.modifier = modifier;

        const bool hintAgrees = edges ? (d.hintedEdges & edges) == edges : d.caption;
        if ((d.motionSamples < 2 && !hintAgrees) || (edges ? !settings_->resizes : !settings_->moves)) {
            magnet_.reset(d.target.visible);
            return;
        }

        if (!d.ready) {
            if ((settings_->magnet.outer || settings_->magnet.inner || settings_->magnet.corners) &&
                !EnumWindows(enumerateWindow, reinterpret_cast<LPARAM>(this))) {
                cancel();
                return;
            }
            d.ready = true;
        }
    } else if (!modifierPressed || !own || mouse.x != d.observedMouse.x || mouse.y != d.observedMouse.y) {
        // Timer and location notifications alone cannot reapply a held correction.
        d.modifier = modifier;
        if (bypass) magnet_.reset(inset(d.observed, margin));
        return;
    }

    d.modifier = modifier;
    if (!d.ready || (d.edges ? !settings_->resizes : !settings_->moves)) return;
    const Rect raw = d.observed;
    const Rect rawVisible = inset(raw, margin);
    if (!bypass) surfaces(rawVisible, mouse, refreshDue);
    if (refreshDue) d.refreshAt = now;
    const Rect desired = outset(magnet_.update(rawVisible, d.edges, settings_->magnet, surfaces_, bypass), margin);
    if (desired == native || !valid(desired)) return;
    if (d.edges && !opposingSidesFixed(desired, raw, d.edges)) {
        magnet_.reset(rawVisible);
        return;
    }
    if (!dragHeld(d.button)) return;
    if (!requestPosition(native, desired, mouse, false)) return;
    d.anchors = bypass ? Anchors{} : captureAnchors();
    d.submittedFrom = native;
    d.submitted = desired;
    d.submittedMouse = mouse;
    d.confirmed = d.confirming = d.wrote = false;
}
}
