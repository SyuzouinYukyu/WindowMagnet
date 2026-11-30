#include "settings.hpp"
#include <algorithm>
#include <iterator>
#include <utility>

namespace wm {
namespace {
constexpr wchar_t runPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t runName[] = L"Window Magnet";
constexpr size_t maxIniSize = 4 * 1024 * 1024;
constexpr int maxExclusions = 10000;

class File {
public:
    HANDLE value = INVALID_HANDLE_VALUE;
    ~File() { close(); }
    BOOL close() {
        if (value == INVALID_HANDLE_VALUE) return TRUE;
        return CloseHandle(std::exchange(value, INVALID_HANDLE_VALUE));
    }
};

std::wstring_view trim(std::wstring_view value) {
    constexpr auto space = L" \t\r\n";
    const auto start = value.find_first_not_of(space);
    if (start == value.npos) return {};
    return value.substr(start, value.find_last_not_of(space) - start + 1);
}

int number(std::wstring_view value, int minimum, int maximum, int fallback) {
    if (value.empty()) return fallback;
    int result = 0;
    for (const auto c : value) {
        if (c < L'0' || c > L'9') return fallback;
        result = result * 10 + (c - L'0');
        if (result > maximum) return fallback;
    }
    return result >= minimum ? result : fallback;
}

struct Line {
    std::wstring text;
    std::wstring_view section() const {
        const auto s = trim(text);
        return s.size() > 2 && s.front() == L'[' && s.back() == L']'
                   ? trim(s.substr(1, s.size() - 2)) : std::wstring_view{};
    }
    std::wstring_view key() const {
        const auto s = trim(text);
        if (s.empty() || s.front() == L';' || s.front() == L'#' || s.front() == L'[') return {};
        const auto equals = s.find(L'=');
        return equals == s.npos ? std::wstring_view{} : trim(s.substr(0, equals));
    }
    std::wstring_view value() const { return trim(std::wstring_view(text).substr(text.find(L'=') + 1)); }
};

struct SettingValue {
    std::wstring section;
    std::wstring key;
    std::wstring value;
    bool written = false;
};

class Document {
public:
    DWORD read(const std::wstring& path) {
        File file;
        file.value = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE |
                                FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file.value == INVALID_HANDLE_VALUE) {
            const auto error = GetLastError();
            return error == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : error;
        }
        LARGE_INTEGER length{};
        if (!GetFileSizeEx(file.value, &length)) return GetLastError();
        if (length.QuadPart > maxIniSize) return ERROR_FILE_TOO_LARGE;
        std::string bytes(static_cast<size_t>(length.QuadPart), '\0');
        DWORD got{};
        if (!ReadFile(file.value, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr)) return GetLastError();
        if (got != bytes.size()) return ERROR_READ_FAULT;
        std::string_view content(bytes);
        if (content.starts_with("\xef\xbb\xbf")) content.remove_prefix(3);
        if (content.empty()) return ERROR_SUCCESS;
        const int chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, content.data(),
                                             static_cast<int>(content.size()), nullptr, 0);
        if (!chars) return GetLastError();
        std::wstring wide(static_cast<size_t>(chars), L'\0');
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, content.data(),
                                 static_cast<int>(content.size()), wide.data(), chars)) return GetLastError();
        if (wide.find(L'\0') != wide.npos) return ERROR_INVALID_DATA;
        size_t first = 0;
        while (first < wide.size()) {
            const auto last = wide.find(L'\n', first);
            auto line = wide.substr(first, last == wide.npos ? last : last - first);
            if (!line.empty() && line.back() == L'\r') line.pop_back();
            lines_.push_back({std::move(line)});
            if (last == wide.npos) break;
            first = last + 1;
        }
        return ERROR_SUCCESS;
    }

    std::wstring_view get(std::wstring_view section, std::wstring_view key, bool* present = nullptr) const {
        if (present) *present = false;
        bool matching = false;
        for (const auto& line : lines_) {
            const auto header = line.section();
            if (!header.empty()) matching = sameName(header, section);
            if (matching && sameName(line.key(), key)) {
                if (present) *present = true;
                return line.value();
            }
        }
        return {};
    }

    std::wstring withFontDefault() const {
        std::wstring output;
        bool added = false;
        const auto item = L"FontSizePt=" + std::to_wstring(fontDefault) + L"\r\n";
        for (const auto& line : lines_) {
            output.append(line.text).append(L"\r\n");
            if (!added && sameName(line.section(), L"Interface")) {
                output.append(item);
                added = true;
            }
        }
        if (!added) output.append(L"\r\n[Interface]\r\n").append(item);
        return output;
    }

    void decode(Settings& settings) const {
        const auto getInt = [this](auto section, auto key, int low, int high, int fallback) {
            return number(get(section, key), low, high, fallback);
        };
        const auto flag = [&getInt](auto section, auto key, bool fallback) {
            return getInt(section, key, 0, 1, fallback ? 1 : 0) != 0;
        };
        settings = {};
        settings.enabled = flag(L"General", L"Enabled", settings.enabled);
        settings.autoStart = flag(L"General", L"AutoStart", settings.autoStart);
        settings.firstRun = flag(L"General", L"FirstRun", settings.firstRun);
        auto& m = settings.magnet;
        m.screen = flag(L"Magnet", L"ScreenEdges", m.screen);
        m.outer = flag(L"Magnet", L"OuterEdges", m.outer);
        m.inner = flag(L"Magnet", L"InnerEdges", m.inner);
        m.corners = flag(L"Magnet", L"AdjacentCorners", m.corners);
        m.range = getInt(L"Magnet", L"AttractionPixels", 1, 100, m.range);
        m.attraction = getInt(L"Magnet", L"AttractionForce", 0, 100, m.attraction);
        m.repulsion = getInt(L"Magnet", L"RepulsionForce", 0, 100, m.repulsion);
        m.disableRepulsion = flag(L"Magnet", L"DisableRepulsion", m.disableRepulsion);
        settings.fast = flag(L"Magnet", L"DisableOnFastMove", settings.fast);
        settings.speed = getInt(L"Magnet", L"SpeedThreshold", 0, 100, settings.speed);
        settings.fontSizePt = getInt(L"Interface", L"FontSizePt", fontMin, fontMax, fontDefault);
        settings.moves = flag(L"Operation", L"EnableMove", settings.moves);
        settings.resizes = flag(L"Operation", L"EnableResize", settings.resizes);
        const auto mod = get(L"Operation", L"TemporaryDisableKey");
        if (sameName(mod, L"Ctrl")) settings.modifier = Modifier::ctrl;
        else if (sameName(mod, L"Alt")) settings.modifier = Modifier::alt;
        else if (sameName(mod, L"None")) settings.modifier = Modifier::none;
        const auto count = getInt(L"Exclusions", L"Count", 0, maxExclusions, 0);
        for (int i = 1; i <= count; ++i) {
            appendExclusion(settings, get(L"Exclusions", L"Exe" + std::to_wstring(i)));
        }
    }

    std::wstring encode(const Settings& settings) const {
        const auto& m = settings.magnet;
        constexpr const wchar_t* mods[]{L"Shift", L"Ctrl", L"Alt", L"None"};
        std::vector<SettingValue> fields{
            {L"General", L"Enabled", std::to_wstring(settings.enabled)},
            {L"General", L"AutoStart", std::to_wstring(settings.autoStart)},
            {L"General", L"FirstRun", std::to_wstring(settings.firstRun)},
            {L"Magnet", L"ScreenEdges", std::to_wstring(m.screen)},
            {L"Magnet", L"OuterEdges", std::to_wstring(m.outer)},
            {L"Magnet", L"InnerEdges", std::to_wstring(m.inner)},
            {L"Magnet", L"AdjacentCorners", std::to_wstring(m.corners)},
            {L"Magnet", L"AttractionPixels", std::to_wstring(m.range)},
            {L"Magnet", L"AttractionForce", std::to_wstring(m.attraction)},
            {L"Magnet", L"RepulsionForce", std::to_wstring(m.repulsion)},
            {L"Magnet", L"DisableRepulsion", std::to_wstring(m.disableRepulsion)},
            {L"Magnet", L"DisableOnFastMove", std::to_wstring(settings.fast)},
            {L"Magnet", L"SpeedThreshold", std::to_wstring(settings.speed)},
            {L"Operation", L"EnableMove", std::to_wstring(settings.moves)},
            {L"Operation", L"EnableResize", std::to_wstring(settings.resizes)},
            {L"Operation", L"TemporaryDisableKey", mods[static_cast<unsigned>(settings.modifier)]},
            {L"Exclusions", L"Count", std::to_wstring(settings.exclusions.size())},
            {L"Interface", L"FontSizePt", std::to_wstring(settings.fontSizePt)}
        };
        for (size_t i = 0; i < settings.exclusions.size(); ++i) {
            fields.push_back({L"Exclusions", L"Exe" + std::to_wstring(i + 1), settings.exclusions[i]});
        }
        std::wstring output;
        std::wstring_view section;
        const auto addField = [&output](SettingValue& field) {
            output.append(field.key).append(L"=").append(field.value).append(L"\r\n");
            field.written = true;
        };
        const auto addMissing = [&](std::wstring_view current) {
            for (auto& field : fields) if (!field.written && sameName(field.section, current)) addField(field);
        };
        for (const auto& line : lines_) {
            const auto header = line.section();
            if (!header.empty()) {
                if (!section.empty()) addMissing(section);
                section = header;
            }
            const auto key = line.key();
            if (!key.empty()) {
                const auto match = std::ranges::find_if(fields, [&](const SettingValue& field) {
                    return sameName(field.section, section) && sameName(field.key, key);
                });
                if (match != fields.end()) {
                    if (!match->written) addField(*match);
                    continue;
                }
                if (sameName(section, L"Exclusions") && key.size() > 3 &&
                    sameName(key.substr(0, 3), L"Exe") && number(key.substr(3), 1, maxExclusions, 0)) continue;
            }
            output.append(line.text).append(L"\r\n");
        }
        if (!section.empty()) addMissing(section);
        for (auto& field : fields) {
            if (field.written) continue;
            const auto name = field.section;
            if (!output.empty()) output.append(L"\r\n");
            output.append(L"[").append(name).append(L"]\r\n");
            addMissing(name);
        }
        return output;
    }
private:
    std::vector<Line> lines_;
};

class PreparedIni {
public:
    ~PreparedIni() { if (!temporary_.empty()) DeleteFileW(temporary_.c_str()); }

    DWORD prepare(const std::wstring& path, const Settings& value) {
        Document document;
        if (const auto error = document.read(path)) return error;
        return prepareData(path, document.encode(value));
    }

    DWORD prepareData(const std::wstring& path, const std::wstring& output) {
        const auto chars = static_cast<int>(output.size());
        const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, output.data(), chars,
                                               nullptr, 0, nullptr, nullptr);
        if (!length) return GetLastError();
        if (static_cast<size_t>(length) + 3 > maxIniSize) return ERROR_FILE_TOO_LARGE;
        std::string bytes = "\xef\xbb\xbf";
        bytes.resize(3 + static_cast<size_t>(length));
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, output.data(), chars,
                                 bytes.data() + 3, length, nullptr, nullptr)) return GetLastError();
        File file;
        for (int index = 0; index < 32; ++index) {
            auto candidate = path + L".tmp." + std::to_wstring(GetCurrentProcessId()) +
                             L"." + std::to_wstring(GetTickCount64()) + L"." + std::to_wstring(index);
            file.value = CreateFileW(candidate.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                     FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file.value != INVALID_HANDLE_VALUE) {
                temporary_ = std::move(candidate);
                break;
            }
            const auto error = GetLastError();
            if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) return error;
        }
        if (file.value == INVALID_HANDLE_VALUE) return ERROR_FILE_EXISTS;
        DWORD written{};
        if (!WriteFile(file.value, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr)) return GetLastError();
        if (written != bytes.size()) return ERROR_WRITE_FAULT;
        if (!FlushFileBuffers(file.value) || !file.close()) return GetLastError();
        return ERROR_SUCCESS;
    }

    DWORD commit(const std::wstring& path) {
        if (!MoveFileExW(temporary_.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return GetLastError();
        temporary_.clear();
        return ERROR_SUCCESS;
    }
private:
    std::wstring temporary_;
};

struct RegistryKey {
    HKEY value{};
    ~RegistryKey() { if (value) RegCloseKey(value); }
};

struct RunEntry {
    bool exists{};
    std::wstring command;
    bool operator==(const RunEntry&) const = default;
};

DWORD readRun(HKEY key, RunEntry& entry) {
    wchar_t buffer[16384]{};
    DWORD bytes = sizeof(buffer), type = 0;
    const auto error = RegQueryValueExW(key, runName, nullptr, &type,
        reinterpret_cast<BYTE*>(buffer), &bytes);
    if (error == ERROR_FILE_NOT_FOUND) { entry = {}; return ERROR_SUCCESS; }
    if (error) return static_cast<DWORD>(error);
    if (type != REG_SZ || bytes < sizeof(wchar_t) || bytes % sizeof(wchar_t) ||
        buffer[bytes / sizeof(wchar_t) - 1] != L'\0' ||
        std::wstring_view(buffer).size() + 1 != bytes / sizeof(wchar_t)) return ERROR_INVALID_DATA;
    entry = {true, buffer};
    return ERROR_SUCCESS;
}

DWORD writeRun(HKEY key, const RunEntry& entry) {
    if (!entry.exists) {
        const auto error = RegDeleteValueW(key, runName);
        return error == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : static_cast<DWORD>(error);
    }
    return static_cast<DWORD>(RegSetValueExW(key, runName, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(entry.command.c_str()),
        static_cast<DWORD>((entry.command.size() + 1) * sizeof(wchar_t))));
}
}

bool sameName(std::wstring_view a, std::wstring_view b) {
    if (a.empty() || b.empty()) return a.empty() && b.empty();
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                 static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

bool validExeName(std::wstring_view name) {
    if (name.size() < 5 || name.size() > 255 || !sameName(name.substr(name.size() - 4), L".exe") ||
        trim(name) != name || name.find_first_of(L"\\/<>:\"|?*") != name.npos) return false;
    return std::ranges::none_of(name, [](wchar_t c) { return c < L' '; });
}

bool isExcluded(const Settings& settings, std::wstring_view name) {
    return std::ranges::any_of(settings.exclusions, [&](const auto& item) { return sameName(name, item); });
}

bool appendExclusion(Settings& settings, std::wstring_view name) {
    if (settings.exclusions.size() >= maxExclusions || !validExeName(name) || isExcluded(settings, name))
        return false;
    settings.exclusions.emplace_back(name);
    return true;
}

std::wstring modulePath() {
    std::wstring path(512, L'\0');
    while (path.size() <= 32768) {
        const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (!length) break;
        if (length < path.size()) { path.resize(length); return path; }
        path.resize(path.size() * 2);
    }
    return {};
}

DWORD loadSettings(const std::wstring& path, Settings& settings, bool* missingFont) {
    Document document;
    const auto error = document.read(path);
    if (!error) {
        document.decode(settings);
        if (missingFont) {
            bool present{};
            document.get(L"Interface", L"FontSizePt", &present);
            *missingFont = !present;
        }
    }
    return error;
}

DWORD backfillFontSetting(const std::wstring& path) {
    Document document;
    if (const auto error = document.read(path)) return error;
    bool present{};
    document.get(L"Interface", L"FontSizePt", &present);
    if (present) return ERROR_SUCCESS;
    PreparedIni file;
    if (const auto error = file.prepareData(path, document.withFontDefault())) return error;
    return file.commit(path);
}

DWORD saveSettings(const std::wstring& path, const Settings& settings) {
    PreparedIni file;
    if (const auto error = file.prepare(path, settings)) return error;
    return file.commit(path);
}

DWORD registeredAutoStart(const std::wstring& executable, bool& registered) {
    RegistryKey key;
    const auto opened = RegOpenKeyExW(HKEY_CURRENT_USER, runPath, 0, KEY_QUERY_VALUE, &key.value);
    if (opened == ERROR_FILE_NOT_FOUND) { registered = false; return ERROR_SUCCESS; }
    if (opened) return static_cast<DWORD>(opened);
    RunEntry value;
    if (const auto error = readRun(key.value, value)) return error;
    registered = value.exists && sameName(value.command, L"\"" + executable + L"\"");
    return ERROR_SUCCESS;
}

SaveResult applySettings(const std::wstring& ini, const std::wstring& executable,
                         const Settings& value, bool changeAutoStart) {
    PreparedIni file;
    if (const auto error = file.prepare(ini, value)) return {error};
    if (!changeAutoStart) return {file.commit(ini)};

    const std::wstring quoted = L"\"" + executable + L"\"";
    // The Run command line has a documented 260-character limit.
    if (quoted.size() > 260) return {ERROR_FILENAME_EXCED_RANGE, 0, true};
    RegistryKey key;
    const auto opened = RegOpenKeyExW(HKEY_CURRENT_USER, runPath, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key.value);
    if (opened) return {static_cast<DWORD>(opened), 0, true};
    RunEntry before;
    if (const auto error = readRun(key.value, before)) return {error, 0, true};
    if (before.exists && !sameName(before.command, quoted)) return {ERROR_ALREADY_EXISTS, 0, true};
    const RunEntry after{value.autoStart, value.autoStart ? quoted : std::wstring{}};
    const bool changed = before != after;
    if (changed) {
        if (const auto error = writeRun(key.value, after)) return {error, 0, true};
    }
    if (const auto error = file.commit(ini)) {
        if (!changed) return {error};
        RunEntry current;
        auto rollback = readRun(key.value, current);
        if (!rollback) rollback = current == after ? writeRun(key.value, before) : ERROR_RETRY;
        return {error, rollback, false};
    }
    return {};
}
}
