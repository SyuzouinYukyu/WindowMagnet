#include "desktop.hpp"
#include <dwmapi.h>
#include <algorithm>
#include <array>
#include <cstdlib>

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

DWORD integrity(HANDLE process, bool& elevated) {
    HANDLE raw{};
    if (!OpenProcessToken(process, TOKEN_QUERY, &raw)) return 0;
    Handle token(raw);
    alignas(TOKEN_MANDATORY_LABEL) std::array<BYTE, 128> buffer{};
    DWORD size{};
    if (!GetTokenInformation(token.value, TokenIntegrityLevel, buffer.data(),
                             static_cast<DWORD>(buffer.size()), &size)) return 0;
    const auto sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer.data())->Label.Sid;
    const auto count = *GetSidSubAuthorityCount(sid);
    if (!count) return 0;
    TOKEN_ELEVATION elevation{};
    if (!GetTokenInformation(token.value, TokenElevation, &elevation, sizeof(elevation), &size)) return 0;
    elevated = elevation.TokenIsElevated != 0;
    return *GetSidSubAuthority(sid, count - 1);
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
int dragButton() { return GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON; }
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

bool acceptedResize(HWND hwnd, Rect proposed, Rect native, unsigned edges, UINT dpi, POINT pointer) {
    const auto awareness = GetAwarenessFromDpiAwarenessContext(GetWindowDpiAwarenessContext(hwnd));
    if (awareness != DPI_AWARENESS_PER_MONITOR_AWARE) {
        POINT first{proposed.left, proposed.top}, last{proposed.right, proposed.bottom};
        if (!PhysicalToLogicalPointForPerMonitorDPI(hwnd, &first) ||
            !PhysicalToLogicalPointForPerMonitorDPI(hwnd, &last) ||
            first.x != proposed.left || first.y != proposed.top ||
            last.x != proposed.right || last.y != proposed.bottom) return false;
    }
    constexpr UINT flags = SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT;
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
                             flags, 15, &result)) return false;
    if (proposed.width() < limits.ptMinTrackSize.x || proposed.width() > limits.ptMaxTrackSize.x ||
        proposed.height() < limits.ptMinTrackSize.y || proposed.height() > limits.ptMaxTrackSize.y) return false;

    RECT preview{proposed.left, proposed.top, proposed.right, proposed.bottom};
    RECT actual{};
    POINT after{};
    // Preview the standard system message. Changes made by the target veto this proposal.
    return SendMessageTimeoutW(hwnd, WM_SIZING, sizingCommand(edges),
        reinterpret_cast<LPARAM>(&preview), flags, 15, &result) &&
        rectFrom(preview) == proposed && GetWindowRect(hwnd, &actual) && rectFrom(actual) == native &&
        GetCursorPos(&after) && after.x == pointer.x && after.y == pointer.y && held(dragButton());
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
    bool unused{};
    ownIntegrity_ = integrity(GetCurrentProcess(), unused);
    LARGE_INTEGER frequency{};
    if (!ownIntegrity_ || !QueryPerformanceFrequency(&frequency)) return false;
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
        PostMessageW(desktop->sink_, beginDragMessage, time, reinterpret_cast<LPARAM>(hwnd));
    }
    if (event == EVENT_SYSTEM_MOVESIZEEND) {
        PostMessageW(desktop->sink_, endDragMessage, time, reinterpret_cast<LPARAM>(hwnd));
    }
}

void CALLBACK Desktop::onLocation(HWINEVENTHOOK hook, DWORD, HWND hwnd, LONG object, LONG child,
                                  DWORD, DWORD time) {
    if (desktop && hook == desktop->location_ && hwnd == desktop->drag_.target.handle &&
        object == OBJID_WINDOW && child == CHILDID_SELF &&
        static_cast<LONG>(time - desktop->drag_.initialTime) >= 0) {
        auto& drag = desktop->drag_;
        drag.dirty = true;
        if (!drag.notificationQueued) {
            drag.notificationQueued = PostMessageW(desktop->sink_, dragLocationMessage, 0, 0) != FALSE;
        }
    }
}

bool Desktop::currentDesktop(HWND hwnd) const {
    if (!desktops_) return false;
    BOOL here{};
    return SUCCEEDED(desktops_->IsWindowOnCurrentVirtualDesktop(hwnd, &here)) && here;
}

bool Desktop::describe(HWND hwnd, Window& value, bool source) const {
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
    if (!currentDesktop(hwnd) || (source && IsHungAppWindow(hwnd))) return false;
    const DWORD application = appProcess(hwnd, pid, name);
    if (!application) return false;
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    bool elevated{};
    const auto level = process.value ? integrity(process.value, elevated) : 0;
    if (!level || elevated || level > ownIntegrity_) return false;
    if (!settings_->exclusions.empty()) {
        Handle child(application == pid ? nullptr :
            OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, application));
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
    value = {hwnd, thread, pid};
    if (refresh(value)) return true;
    if (!source) return false;
    // WindowRect and the compositor can expose different frames at move start.
    // Keep the session, but the first correction still requires a coherent visible frame.
    RECT native{};
    if (!GetWindowRect(hwnd, &native)) return false;
    value.outer = value.visible = rectFrom(native);
    return valid(value.outer);
}

bool Desktop::refresh(Window& value) const {
    value.good = basic(value.handle, value.thread, value.process) && currentDesktop(value.handle) &&
                 geometry(value.handle, value.outer, value.visible);
    return value.good;
}

BOOL CALLBACK Desktop::enumerateWindow(HWND hwnd, LPARAM parameter) {
    auto& self = *reinterpret_cast<Desktop*>(parameter);
    if (hwnd == self.drag_.target.handle) return TRUE;
    Window candidate;
    try {
        if (self.describe(hwnd, candidate, false)) self.windows_.push_back(candidate);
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
    if (drag_.target.handle == hwnd) return;
    if (!settings_->enabled || (!settings_->moves && !settings_->resizes) ||
        (!settings_->magnet.attraction && !settings_->magnet.repulsion) ||
        (!settings_->magnet.screen && !settings_->magnet.outer &&
         !settings_->magnet.inner && !settings_->magnet.corners) || !held(dragButton())) return;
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
    if (!GetCursorPos(&cursor) || !describe(hwnd, d.target, true)) { cancel(); return; }
    DWORD_PTR hit{};
    // A custom frame or a moving pointer can make the delayed hit-test inconclusive.
    if (cursor.x >= -32768 && cursor.x <= 32767 && cursor.y >= -32768 && cursor.y <= 32767) {
        SendMessageTimeoutW(hwnd, WM_NCHITTEST, 0,
            MAKELPARAM(static_cast<short>(cursor.x), static_cast<short>(cursor.y)),
            SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT, 12, &hit);
    }
    d.hintedEdges = resizeEdges(hit);
    d.caption = hit == HTCAPTION;
    d.observed = d.target.outer;
    d.frameMargin = margins(d.target.outer, d.target.visible);
    d.observedMouse = d.mouse = cursor;
    d.dpi = GetDpiForWindow(hwnd);
    d.initialTime = eventTime;
    BOOL arrange = TRUE;
    SystemParametersInfoW(SPI_GETWINARRANGING, 0, &arrange, 0);
    d.arranging = arrange != FALSE;
    magnet_.reset(d.target.visible);
    speed_.reset();
    if (!EnumDisplayMonitors(nullptr, nullptr, enumerateMonitor, reinterpret_cast<LPARAM>(&monitors_)) ||
        monitors_.empty()) { cancel(); return; }

    location_ = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr,
        onLocation, d.target.process, d.target.thread, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    if (!SetTimer(sink_, dragTimer, 10, nullptr)) { cancel(); return; }
    d.lastTick = d.loopAt = counter();
}

void Desktop::cancel() {
    if (drag_.target.handle) KillTimer(sink_, dragTimer);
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

bool Desktop::screenReserved(POINT point) const {
    const auto handle = MonitorFromPoint(point, MONITOR_DEFAULTTONULL);
    if (!handle) return true;
    for (const auto& item : monitors_) {
        if (item.handle != handle) continue;
        const auto bounds = item.bounds;
        const int topBand = drag_.arranging ? std::max(8, MulDiv(10, static_cast<int>(drag_.dpi), 96)) : 2;
        const int sideBand = drag_.arranging ? 4 : 2;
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

void Desktop::tick(bool location) {
    if (location) drag_.notificationQueued = false;
    if (!drag_.target.handle) return;
    update();
}
void Desktop::end(HWND hwnd, DWORD time) {
    if (drag_.target.handle == hwnd && static_cast<LONG>(time - drag_.initialTime) >= 0) cancel();
}

void Desktop::update() {
    auto& d = drag_;
    const auto hwnd = d.target.handle;
    const auto now = counter();
    if (now - d.lastTick < frequency_ / 120) return;
    const auto foreground = GetForegroundWindow();
    if (!settings_->enabled || !basic(hwnd, d.target.thread, d.target.process) ||
        IsHungAppWindow(hwnd) || !foreground || GetAncestor(foreground, GA_ROOT) != hwnd ||
        !held(dragButton()) || held(VK_ESCAPE)) { cancel(); return; }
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
    }
    const bool fast = speed_.update(dx, dy, dt, settings_->speed);
    const bool reserved = screenReserved(mouse);
    const bool bypass = (settings_->fast && fast) || modifierHeld(settings_->modifier) || reserved || dt > 0.15;
    d.lastTick = now;
    d.mouse = mouse;
    const bool refreshDue = now - d.refreshAt >= frequency_ / 25;
    if (!d.dirty && !d.pending && !dx && !dy && !refreshDue) return;
    if (!refresh(d.target)) return;
    d.dirty = false;

    const Rect native = d.target.outer;
    const UINT dpi = GetDpiForWindow(hwnd);
    const Rect margin = margins(native, d.target.visible);
    if (d.pending) {
        if (native != d.submitted &&
            (native == d.submittedFrom || now - d.sentAt < frequency_ / 18 ||
             now - d.inputAt > frequency_ / 8)) return;
        d.pending = false;
    }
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
        return;
    }

    const Rect previous = d.observed;
    if (!own && native != previous) {
        const LONG deltaX = mouse.x - d.observedMouse.x, deltaY = mouse.y - d.observedMouse.y;
        const bool recent = d.inputAt && now - d.inputAt <= frequency_ / 12;
        const int inputX = deltaX ? deltaX : (recent ? d.inputDelta.x : 0);
        const int inputY = deltaY ? deltaY : (recent ? d.inputDelta.y : 0);
        const auto motion = nativeMotion(previous, native, d.hintedEdges, d.motionSamples ? d.edges : 0,
            (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME) != 0, inputX, inputY);
        if (!motion.valid) {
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
    } else if (!d.ready || (mouse.x != d.observedMouse.x || mouse.y != d.observedMouse.y)) {
        // Holding our own rectangle conveys no fresh native input.
        if (bypass) magnet_.reset(inset(d.observed, margin));
        return;
    }

    if (!d.ready || (d.edges ? !settings_->resizes : !settings_->moves)) return;
    const Rect raw = d.observed;
    const Rect rawVisible = inset(raw, margin);
    if (!bypass) surfaces(rawVisible, mouse, refreshDue);
    if (refreshDue) d.refreshAt = now;
    const Rect desired = outset(magnet_.update(rawVisible, d.edges, settings_->magnet, surfaces_, bypass), margin);
    if (desired == native || !valid(desired) ||
        (d.sentAt && now - d.sentAt < frequency_ / 120)) return;
    if (d.edges && (!opposingSidesFixed(desired, raw, d.edges) ||
        !acceptedResize(hwnd, desired, native, d.edges, dpi, mouse))) {
        magnet_.reset(rawVisible);
        return;
    }
    POINT current{};
    RECT actual{};
    if (!held(dragButton()) || held(VK_ESCAPE) || !systemDrag(hwnd, d.target.thread) ||
        !GetCursorPos(&current) || current.x != mouse.x || current.y != mouse.y ||
        !GetWindowRect(hwnd, &actual) || rectFrom(actual) != native) return;

    UINT flags = SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE | SWP_NOZORDER |
                 SWP_NOOWNERZORDER | SWP_DEFERERASE;
    if (!d.edges) flags |= SWP_NOSIZE;
    if (!SetWindowPos(hwnd, nullptr, desired.left, desired.top, desired.width(), desired.height(), flags)) return;
    d.submittedFrom = native;
    d.submitted = desired;
    d.pending = d.wrote = true;
    d.sentAt = now;
}
}
