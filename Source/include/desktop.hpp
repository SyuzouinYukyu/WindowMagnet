#pragma once
#include "desktop_policy.hpp"
#include "settings.hpp"
#include <shobjidl.h>
#include <array>
#include <memory>

namespace wm {
inline constexpr UINT beginDragMessage = WM_APP + 10;
inline constexpr UINT endDragMessage = WM_APP + 11;
inline constexpr UINT dragLocationMessage = WM_APP + 12;

class Desktop {
public:
    Desktop() = default;
    ~Desktop();
    Desktop(const Desktop&) = delete;
    Desktop& operator=(const Desktop&) = delete;

    bool attach(HWND sink, const Settings& settings);
    void begin(HWND hwnd, DWORD eventTime);
    void end(HWND hwnd, DWORD eventTime);
    void tick(UINT_PTR session, bool location = false);
    void rawMouse(HRAWINPUT input, DWORD eventTime);
    void cancel();
private:
    struct Monitor {
        HMONITOR handle{};
        Rect bounds{}, work{};
    };
    struct Window {
        HWND handle{};
        DWORD thread{}, process{}, application{};
        Rect outer{}, visible{};
        ATOM windowClass{};
        bool good{};
    };
    struct Anchor {
        Surface surface{};
        Window window{};
    };
    using Anchors = std::array<Anchor, 2>;
    struct Position;
    enum class Phase { dragging, released, committing };
    struct Drag {
        Window target;
        Rect submitted{}, submittedFrom{}, observed{}, frameMargin{}, nextMargin{};
        POINT mouse{}, observedMouse{}, inputDelta{}, submittedMouse{};
        Anchors anchors{};
        unsigned edges{}, hintedEdges{}, motionSamples{};
        UINT dpi{}, nextDpi{};
        DWORD initialTime{}, lastHeldTime{}, confirmedAt{}, releaseSeen{}, endTime{}, inputOnRelease{};
        UINT_PTR session{};
        int button{};
        LONGLONG lastTick{}, refreshAt{}, loopAt{}, inputAt{};
        Phase phase{};
        bool confirming{}, confirmed{}, wrote{}, dirty{}, notificationQueued{}, arranging{}, caption{}, ready{},
            marginPending{}, rawRegistered{}, modifier{}, ended{}, upSeen{}, destroyed{};
    };

    static void CALLBACK lifecycle(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    static void CALLBACK onLocation(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    static BOOL CALLBACK enumerateWindow(HWND, LPARAM);
    static BOOL CALLBACK enumerateMonitor(HMONITOR, HDC, LPRECT, LPARAM);
    bool permitsProcess(HANDLE process, DWORD pid, WindowRole role) const;
    bool describe(HWND hwnd, Window& value, WindowRole role) const;
    bool refresh(Window& value) const;
    bool currentDesktop(HWND hwnd) const;
    bool screenReserved(POINT point, bool final = false) const;
    void surfaces(Rect raw, POINT point, bool recheck);
    Anchors captureAnchors() const;
    bool validateAnchors() const;
    bool requestPosition(Rect before, Rect desired, POINT pointer, bool final);
    void release(bool fromRaw = false);
    void finish();
    void update();
    HWND sink_{};
    const Settings* settings_{};
    HWINEVENTHOOK lifecycle_{}, location_{};
    IVirtualDesktopManager* desktops_{};
    LONGLONG frequency_{};
    DWORD ownPid_{}, ownSession_{};
    WindowAccess ownAccess_;
    alignas(SID) std::array<BYTE, SECURITY_MAX_SID_SIZE> ownUser_{};
    UINT_PTR nextSession_{10};
    Drag drag_{};
    std::shared_ptr<Position> position_;
    Magnet magnet_;
    Speed speed_;
    std::vector<Window> windows_;
    std::vector<Monitor> monitors_;
    std::vector<Surface> surfaces_;
};
}
