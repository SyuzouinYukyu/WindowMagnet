#pragma once
#include "desktop.hpp"
#include "font_layout.hpp"
#include "resource.h"

namespace wm {
inline constexpr wchar_t versionTitle[] = L"Window Magnet v1.0.2";

class App {
public:
    explicit App(HINSTANCE instance) : instance_(instance) {}
    ~App();
    int run();
private:
    static LRESULT CALLBACK WindowProcedure(HWND, UINT, WPARAM, LPARAM);
    static INT_PTR CALLBACK SettingsProcedure(HWND, UINT, WPARAM, LPARAM);
    static INT_PTR CALLBACK AboutProcedure(HWND, UINT, WPARAM, LPARAM);
    LRESULT message(UINT, WPARAM, LPARAM);
    INT_PTR dialogMessage(UINT, WPARAM, LPARAM);
    void tray(bool add);
    void menu(POINT point);
    void command(unsigned value);
    void configure(bool exclusions);
    void about();
    bool fontShortcut(const MSG& msg, HWND window);
    bool zoomWheel(HWND window, WPARAM value);
    void changeFont(HWND window, int value);
    void fontHint(int points);
    bool apply(const Settings& value, bool changeAutoStart, HWND parent);
    void report(HWND parent, const wchar_t* operation, DWORD code, DWORD rollback = 0) const;
    void fillDialog();
    void setControlState();
    void showDistances();
    bool readDialog();
    void updateList();
    void includeExe(std::wstring_view name);
    void browse();

    HINSTANCE instance_{};
    HANDLE mutex_{};
    HWND sink_{}, dialog_{}, about_{};
    HWND wheelWindow_{};
    int wheelDelta_{}, aboutPoints_{fontDefault};
    FontLayout settingsLayout_, aboutLayout_;
    HICON on_{}, off_{};
    UINT taskbarCreated_{};
    bool trayAdded_{}, sessionNotification_{}, filling_{}, autoStartTouched_{};
    std::wstring executable_, ini_;
    Settings settings_, draft_;
    Desktop desktop_;
};
}
