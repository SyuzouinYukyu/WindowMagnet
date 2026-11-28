#pragma once
#include "geometry.hpp"
#include <windows.h>
#include <string>
#include <string_view>
#include <vector>

namespace wm {
inline constexpr int fontMin = 9, fontDefault = 11, fontMax = 14;
enum class Modifier { shift, ctrl, alt, none };
struct Settings {
    MagnetOptions magnet;
    bool enabled = true;
    bool moves = true;
    bool resizes = true;
    bool fast = true;
    bool autoStart = false;
    bool firstRun = true;
    int speed = 26;
    int fontSizePt = fontDefault;
    Modifier modifier = Modifier::shift;
    std::vector<std::wstring> exclusions;
};

bool sameName(std::wstring_view a, std::wstring_view b);
bool validExeName(std::wstring_view name);
bool isExcluded(const Settings& settings, std::wstring_view name);
bool appendExclusion(Settings& settings, std::wstring_view name);
std::wstring modulePath();
DWORD loadSettings(const std::wstring& path, Settings& settings, bool* missingFont = nullptr);
DWORD saveSettings(const std::wstring& path, const Settings& settings);
DWORD backfillFontSetting(const std::wstring& path);
DWORD registeredAutoStart(const std::wstring& executable, bool& registered);

struct SaveResult {
    DWORD error{};
    DWORD rollback{};
    bool registry{};
};
SaveResult applySettings(const std::wstring& ini, const std::wstring& executable,
                         const Settings& value, bool changeAutoStart);
}
