#pragma once
#include <windows.h>

namespace wm {
enum class WindowRole { operation, surface };

struct WindowAccess {
    DWORD integrity{};
    bool elevated{};
};

constexpr bool permitsWindow(WindowAccess own, WindowAccess target, WindowRole role) {
    if (!own.integrity || !target.integrity || target.integrity >= SECURITY_MANDATORY_SYSTEM_RID) return false;
    if (role == WindowRole::surface) return true;
    return target.integrity <= own.integrity && (!target.elevated || own.elevated);
}

constexpr bool eventAtOrAfter(DWORD eventTime, DWORD startTime) {
    return static_cast<LONG>(eventTime - startTime) >= 0;
}

constexpr int primaryButton(bool swapped) { return swapped ? VK_RBUTTON : VK_LBUTTON; }
constexpr USHORT primaryButtonUp(int button) {
    return button == VK_RBUTTON ? RI_MOUSE_RIGHT_BUTTON_UP : RI_MOUSE_LEFT_BUTTON_UP;
}

constexpr DWORD releaseBudget = 250;
constexpr DWORD endBudget = 100;
constexpr bool withinPositionCommit(DWORD now, DWORD released, DWORD ended) {
    return now - released < releaseBudget && now - ended < endBudget &&
        eventAtOrAfter(ended, released);
}
}
