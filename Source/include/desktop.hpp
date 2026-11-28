#pragma once
#include "settings.hpp"
#include <shobjidl.h>

namespace wm {
inline constexpr UINT beginDragMessage = WM_APP + 10;
inline constexpr UINT endDragMessage = WM_APP + 11;
inline constexpr UINT dragLocationMessage = WM_APP + 12;
inline constexpr UINT_PTR dragTimer = 10;

class Desktop {
public:
    Desktop() = default;
    ~Desktop();
    Desktop(const Desktop&) = delete;
    Desktop& operator=(const Desktop&) = delete;

    bool attach(HWND sink, const Settings& settings);
    void begin(HWND hwnd, DWORD eventTime);
    void end(HWND hwnd, DWORD eventTime);
    void tick(bool location = false);
    void cancel();
private:
    struct Monitor {
        HMONITOR handle{};
        Rect bounds{}, work{};
    };
    struct Window {
        HWND handle{};
        DWORD thread{}, process{};
        Rect outer{}, visible{};
        bool good{};
    };
    struct Drag {
        Window target;
        Rect submitted{}, submittedFrom{}, observed{}, frameMargin{}, nextMargin{};
        POINT mouse{}, observedMouse{}, inputDelta{};
        unsigned edges{}, hintedEdges{}, motionSamples{};
        UINT dpi{}, nextDpi{};
        DWORD initialTime{};
        LONGLONG lastTick{}, sentAt{}, refreshAt{}, loopAt{}, inputAt{};
        bool pending{}, wrote{}, dirty{}, notificationQueued{}, arranging{}, caption{}, ready{}, marginPending{};
    };

    static void CALLBACK lifecycle(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    static void CALLBACK onLocation(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    static BOOL CALLBACK enumerateWindow(HWND, LPARAM);
    static BOOL CALLBACK enumerateMonitor(HMONITOR, HDC, LPRECT, LPARAM);
    bool describe(HWND hwnd, Window& value, bool source) const;
    bool refresh(Window& value) const;
    bool currentDesktop(HWND hwnd) const;
    bool screenReserved(POINT point) const;
    void surfaces(Rect raw, POINT point, bool recheck);
    void update();
    HWND sink_{};
    const Settings* settings_{};
    HWINEVENTHOOK lifecycle_{}, location_{};
    IVirtualDesktopManager* desktops_{};
    LONGLONG frequency_{};
    DWORD ownPid_{}, ownIntegrity_{};
    Drag drag_{};
    Magnet magnet_;
    Speed speed_;
    std::vector<Window> windows_;
    std::vector<Monitor> monitors_;
    std::vector<Surface> surfaces_;
};
}
