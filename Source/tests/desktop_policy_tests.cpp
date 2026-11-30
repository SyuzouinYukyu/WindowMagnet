#include "desktop_policy.hpp"
#include <cstdio>

using namespace wm;
namespace {
unsigned passed{}, failed{};

void check(const char* name, bool success) {
    std::printf("%s %s\n", success ? "PASS" : "FAIL", name);
    success ? ++passed : ++failed;
}
}

int main() {
    constexpr WindowAccess normal{SECURITY_MANDATORY_MEDIUM_RID, false};
    constexpr WindowAccess elevated{SECURITY_MANDATORY_HIGH_RID, true};
    constexpr WindowAccess mediumElevated{SECURITY_MANDATORY_MEDIUM_RID, true};
    constexpr WindowAccess higher{SECURITY_MANDATORY_HIGH_RID + 1, true};
    constexpr WindowAccess system{SECURITY_MANDATORY_SYSTEM_RID, true};
    constexpr auto operates = WindowRole::operation;
    constexpr auto reads = WindowRole::surface;
    check("standard drag with standard surface", permitsWindow(normal, normal, operates) &&
        permitsWindow(normal, normal, reads));
    check("standard drag with elevated read-only surface", permitsWindow(normal, normal, operates) &&
        permitsWindow(normal, elevated, reads));
    check("standard process cannot move an elevated window", !permitsWindow(normal, elevated, operates) &&
        !permitsWindow(normal, mediumElevated, operates));
    check("elevated process can move standard window toward elevated surface",
        permitsWindow(elevated, normal, operates) && permitsWindow(elevated, elevated, reads));
    check("elevated process can move elevated window toward standard surface",
        permitsWindow(elevated, elevated, operates) && permitsWindow(elevated, normal, reads));
    check("elevated subject and elevated surface", permitsWindow(elevated, elevated, operates) &&
        permitsWindow(elevated, elevated, reads));
    check("higher integrity target is read-only", !permitsWindow(elevated, higher, operates) &&
        permitsWindow(elevated, higher, reads));
    check("system and unknown integrity are excluded", !permitsWindow(elevated, system, reads) &&
        !permitsWindow(elevated, system, operates) && !permitsWindow(elevated, {}, reads));
    check("stale events are rejected", !eventAtOrAfter(998, 1000) &&
        eventAtOrAfter(1000, 1000) && eventAtOrAfter(1002, 1000));
    check("WinEvent time wraps without reactivating old notifications",
        eventAtOrAfter(2, 0xfffffffe) && !eventAtOrAfter(0xfffffffe, 2));
    check("normal primary button is the physical left button", primaryButton(false) == VK_LBUTTON &&
        primaryButtonUp(primaryButton(false)) == RI_MOUSE_LEFT_BUTTON_UP);
    check("swapped primary button is the physical right button", primaryButton(true) == VK_RBUTTON &&
        primaryButtonUp(primaryButton(true)) == RI_MOUSE_RIGHT_BUTTON_UP);
    check("normal release and native exit allow a short commit window",
        withinPositionCommit(1030, 1000, 1015) && withinPositionCommit(1000, 1000, 1000));
    check("stale native exit is rejected", !withinPositionCommit(1030, 1020, 1015));
    check("both independent deadlines suppress a late commit",
        !withinPositionCommit(1115, 1000, 1015) && !withinPositionCommit(1250, 1000, 1240));
    check("commit deadline handles tick count rollover",
        withinPositionCommit(15, 0xfffffff0, 3) && !withinPositionCommit(103, 0xfffffff0, 3));
    std::printf("desktop policy: pass=%u fail=%u\n", passed, failed);
    return failed ? 1 : 0;
}
