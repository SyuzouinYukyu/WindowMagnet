#pragma once
#include <windows.h>
#include <vector>

namespace wm {
class FontLayout {
public:
    ~FontLayout();
    FontLayout() = default;
    FontLayout(const FontLayout&) = delete;
    FontLayout& operator=(const FontLayout&) = delete;

    bool attach(HWND window);
    bool fit(int points, UINT dpi, const RECT* suggested = nullptr);
    void scroll(int scrollbar, unsigned action);
    bool wheel(WPARAM value);
    void reveal(HWND control);
    void clear();
private:
    struct Control {
        HWND window;
        RECT bounds;
    };
    void arrange();
    void setOffset(int x, int y);
    HWND window_{};
    HFONT font_{};
    int points_{}, originalWidth_{}, originalHeight_{}, characterWidth_{}, line_{};
    UINT dpi_{};
    std::vector<Control> controls_;
    SIZE base_{}, content_{}, viewport_{};
    POINT offset_{};
    double scaleX_{1}, scaleY_{1};
};
}
