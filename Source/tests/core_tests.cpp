#include "settings.hpp"
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using namespace wm;
namespace {
unsigned good{}, bad{};
void check(const char* name, bool value) {
    if (value) ++good;
    else { ++bad; std::printf("FAIL %s\n", name); }
}
Rect box(int x, int y = 0, int width = 80, int height = 70) {
    return {x, y, x + width, y + height};
}

void attractionOnlyTests() {
    const std::array wall{Surface{{100, -60, 280, 160}, 1, Kind::outer}};
    auto options = MagnetOptions{36, 100, 0, true, true, true, true};
    for (const int configured : {0, 1, 15, 50, 100}) {
        options.repulsion = configured;
        options.disableRepulsion = false;
        check("OFF uses the configured repulsion", options.effectiveRepulsion() == configured);
        options.disableRepulsion = true;
        check("ON bypasses repulsion and keeps its configured value",
              options.effectiveRepulsion() == 0 && options.repulsion == configured);
        Magnet actual, zero;
        auto zeroOptions = options;
        zeroOptions.repulsion = 0;
        zeroOptions.disableRepulsion = false;
        actual.reset(box(-25));
        zero.reset(box(-25));
        bool same = true;
        for (const int x : {-16, 18, 21, 22, 35, 18, 16, 19})
            same &= actual.update(box(x), 0, options, wall) == zero.update(box(x), 0, zeroOptions, wall);
        check("ON produces the same rectangle sequence as zero repulsion", same);
    }

    const std::array screen{Surface{{0,-130,700,800}, 21, Kind::work}};
    const std::array inner{Surface{{100,-150,300,220}, 22, Kind::outer}};
    const std::array corner{Surface{{100,100,190,220}, 23, Kind::outer}};
    Magnet replay;
    replay.reset(box(58));
    check("ON preserves screen attraction", replay.update(box(35), 0, options, screen) == box(0));
    replay.reset(box(50,50,50,44));
    check("ON preserves inner attraction", replay.update(box(70,50,50,44), 0, options, inner) == box(100,50,50,44));
    replay.reset(box(-22,-11));
    check("ON preserves adjacent corner attraction", replay.update(box(2,8), 0, options, corner) == box(20,30));
    replay.reset({-35,0,55,64});
    check("ON preserves outer attraction and fixed resize edges",
          replay.update({-35,0,75,64}, right, options, wall) == Rect{-35,0,100,64} &&
          replay.update({-35,0,102,64}, right, options, wall) == Rect{-35,0,102,64});
    replay.reset(box(-25));
    check("ON respects bypass and disabled attraction targets",
          replay.update(box(-16), 0, options, wall, true) == box(-16) &&
          replay.update(box(-12), 0, MagnetOptions{36,100,100,false,false,false,false,true}, wall) == box(-12));

    auto outerOnly = MagnetOptions{36,0,100,false,true,false,false};
    replay.reset(box(19));
    check("OFF creates a repulsion hold for the test",
          replay.update(box(21), 0, outerOnly, wall) == box(20) && replay.guides()[0].id == 1);
    outerOnly.disableRepulsion = true;
    outerOnly.attraction = 100;
    check("ON discards the old repulsion hold during attraction",
          replay.update(box(22), 0, outerOnly, wall) == box(22) && !replay.guides()[0].id);
    outerOnly.attraction = 0;
    check("ON with no attraction produces no coordinate correction or guide",
          replay.update(box(24), 0, outerOnly, wall) == box(24) && !replay.guides()[0].id);
    outerOnly.disableRepulsion = false;
    check("OFF does not revive an old hold and restores resistance at a fresh crossing",
          replay.update(box(25), 0, outerOnly, wall) == box(25) &&
          replay.update(box(19), 0, outerOnly, wall) == box(19) &&
          replay.update(box(21), 0, outerOnly, wall) == box(20));
}

void geometryTests() {
    const std::array wall{Surface{{100, -60, 280, 160}, 1, Kind::outer}};
    Magnet m;
    MagnetOptions opts;
    opts.screen = false;
    {
        MagnetOptions reported{36, 100, 0, true, true, true, true};
        Magnet replay;
        check("reported configuration has 36 px attraction and no resistance",
              distance(reported.range, reported.attraction) == 36 && distance(reported.range, reported.repulsion) == 0);
        replay.reset(box(-25));
        check("reported outer attracts from exactly 36 px", replay.update(box(-16), 0, reported, wall) == box(20));
        check("reported crossing has no resistance", replay.update(box(22), 0, reported, wall) == box(22));
        const std::array screen{Surface{{0,-130,700,800}, 21, Kind::work}};
        replay.reset(box(58));
        check("reported screen attracts through work boundary", replay.update(box(35), 0, reported, screen) == box(0));
        const std::array inner{Surface{{100,-150,300,220}, 22, Kind::outer}};
        replay.reset(box(50,50,50,44));
        check("reported inner aligns matching edges", replay.update(box(70,50,50,44), 0, reported, inner) == box(100,50,50,44));
        const std::array corner{Surface{{100,100,190,220}, 23, Kind::outer}};
        replay.reset(box(-22,-11));
        check("reported corner applies both axes", replay.update(box(2,8), 0, reported, corner) == box(20,30));
        replay.reset({-35, 0, 55, 64});
        check("reported resize fixes opposing edges",
              replay.update({-35, 0, 75, 64}, right, reported, wall) == Rect{-35,0,100,64});
        check("reported disappearance cancels hold", replay.update({-35,0,75,64}, right, reported, {}) == Rect{-35,0,75,64});
    }
    const auto observed = box(30, 100);
    auto motion = nativeMotion(observed, box(49,100), 0, 0, true, 7, 0);
    check("native motion accepts a tested 12 px start offset", motion.valid && motion.edges == 0);
    motion = nativeMotion(observed, box(41,96), 0, 0, true, 11, -4);
    check("custom caption infers motion from native geometry and pointer", motion.valid && motion.edges == 0);
    check("unrelated native position is ignored without pointer input",
          !nativeMotion(observed, box(48,100), 0, 0, true, 0, 0).valid);
    check("reversed native input requires coherent direction",
          !nativeMotion(observed, box(41,100), 0, 0, true, -3, 0).valid);
    check("native right resize follows only the operated edge",
          nativeMotion(observed, {30,100,145,170}, right, 0, true, 35, 0).edges == right);
    check("native right resize does not bypass its aspect constraint",
          !nativeMotion(observed, {30,100,145,191}, right, 0, true, 35, 0).valid);
    check("native snap-style opposing changes are ignored",
          !nativeMotion(observed, {0,0,450,600}, 0, 0, true, -40, -60).valid);
    {
        const Rect before{100, 120, 300, 380};
        const Rect sideResize{100, 120, 312, 380};
        const Rect cornerResize{100, 115, 312, 380};
        const std::array target{Surface{{320, 112, 560, 440}, 1, Kind::outer}};
        MagnetOptions options{36, 100, 0, false, false, false, true};
        Magnet replay;
        const auto staleCorner = nativeMotion(before, sideResize, top | right, 0, true, 12, 0);
        replay.reset(before);
        check("late corner hit cannot correct an unmoved top edge",
              staleCorner.valid && staleCorner.edges == right &&
              replay.update(sideResize, staleCorner.edges, options, target) == sideResize);
        options.outer = true;
        replay.reset(before);
        check("late corner hit still permits right edge attraction",
              staleCorner.valid && replay.update(sideResize, staleCorner.edges, options, target) ==
                                       Rect{100, 120, 320, 380});
        const auto wrongSide = nativeMotion(before, sideResize, top, 0, true, 12, 0);
        check("contradictory side hit yields to observed right edge", wrongSide.valid && wrongSide.edges == right);
        const auto directCorner = nativeMotion(before, cornerResize, top | right, 0, true, 12, -5);
        check("normal corner identifies both moved edges", directCorner.valid && directCorner.edges == (top | right));
        options.outer = false;
        replay.reset(before);
        check("normal corner snaps both edges and preserves the other two",
              directCorner.valid && replay.update(cornerResize, directCorner.edges, options, target) ==
                                        Rect{100, 112, 320, 380});
        const auto nextAxis = nativeMotion(sideResize, cornerResize, top | right, right, true, 0, -5);
        const auto noHintCorner = nativeMotion(sideResize, cornerResize, 0, right, true, 0, -5);
        check("corner also recognizes an axis that moves on a later sample",
              nextAxis.valid && nextAxis.edges == (top | right) &&
              noHintCorner.valid && noHintCorner.edges == (top | right));
        check("side resize cannot switch to the opposing edge within a sample sequence",
              !nativeMotion(sideResize, {106, 120, 312, 380}, 0, right, true, 6, 0).valid);
        check("a side hit with a dependent size change cannot be used as a corner",
              !nativeMotion(before, {100, 120, 312, 392}, right, 0, true, 12, 12).valid);
        check("a conflicting corner hit cannot redirect a size-constrained change",
              !nativeMotion(before, {100, 120, 312, 392}, top | right, 0, true, 12, 12).valid);
    }
    check("default Da", distance(15, 75) == 11);
    check("default Dr", distance(15, 15) == 2);
    check("0% across range", distance(1, 0) == 0 && distance(100, 0) == 0);
    check("1% across range", distance(1, 1) == 1 && distance(15, 1) == 1 && distance(100, 1) == 1);
    check("100% across range", distance(1, 100) == 1 && distance(15, 100) == 15 && distance(100, 100) == 100);
    check("round half up", distance(10, 15) == 2 && distance(90, 25) == 23);
    m.reset(box(5));
    check("outer starts at 11", m.update(box(9), 0, opts, wall) == box(20));
    check("held on stationary raw input", m.update(box(9), 0, opts, wall) == box(20));
    check("aligned visible bounds", m.update(box(19), 0, opts, wall).right == 100);
    check("weak resistance inside", m.update(box(21), 0, opts, wall).right == 100);
    check("pass past Dr", m.update(box(23), 0, opts, wall) == box(23));
    check("no pull after crossing", m.update(box(24), 0, opts, wall) == box(24));
    check("direction reversal reacquires", m.update(box(18), 0, opts, wall) == box(18) &&
                                           m.update(box(19), 0, opts, wall) == box(20));
    check("retreat releases on entry side", m.update(box(15), 0, opts, wall) == box(15));
    m.reset(box(5));
    opts.attraction = 100;
    opts.repulsion = 0;
    check("100/0 attraction start at 15", m.update(box(5), 0, opts, wall) == box(5) &&
        m.update(box(6), 0, opts, wall) == box(20));
    check("100/0 unobstructed crossing", m.update(box(21), 0, opts, wall) == box(21));
    m.reset(box(2));
    opts.repulsion = 100;
    check("100/100 attraction and resistance", m.update(box(5), 0, opts, wall) == box(20) &&
        m.update(box(35), 0, opts, wall) == box(20) && m.update(box(36), 0, opts, wall) == box(36));
    m.reset(box(14));
    opts.attraction = 0;
    check("0/100 free approach", m.update(box(19), 0, opts, wall) == box(19));
    check("0/100 resists unlatched crossing", m.update(box(21), 0, opts, wall) == box(20));
    check("0/100 exit on original side", m.update(box(19), 0, opts, wall) == box(19));
    m.reset(box(24));
    check("0/100 preexisting overlap", m.update(box(25), 0, opts, wall) == box(25));
    m.reset(box(18));
    opts.repulsion = 0;
    check("0/0 whole geometry unchanged", m.update(box(21), 0, opts, wall) == box(21));
    m.reset(box(18));
    opts.attraction = 1;
    opts.repulsion = 1;
    opts.range = 1;
    check("1px & 1% attract and resist", m.update(box(19), 0, opts, wall) == box(20) &&
        m.update(box(21), 0, opts, wall) == box(20) && m.update(box(22), 0, opts, wall) == box(22));

    opts = {};
    opts.outer = false;
    m.reset(box(5));
    check("outer disabled", m.update(box(15), 0, opts, wall) == box(15));
    opts.screen = false; opts.inner = true;
    m.reset(box(80));
    check("inner partial overlap", m.update(box(94, 130), 0, opts, wall) == box(100, 130));
    opts.inner = false;
    m.reset(box(80));
    check("inner disabled", m.update(box(94, 130), 0, opts, wall) == box(94, 130));

    const std::array panel{Surface{{-280, -140, 300, 210}, 2, Kind::work, all}};
    opts.screen = true;
    m.reset(box(-250, -118));
    check("negative work area", m.update(box(-275, -134), 0, opts, panel) == box(-280, -140));
    const std::array seam{Surface{{-280, -140, 300, 210}, 2, Kind::screen, all & ~left}};
    m.reset(box(-250, 0));
    check("masked shared seam", m.update(box(-275, 0), 0, opts, seam) == box(-275));
    m.reset(box(-250, 0));
    check("monitor perimeter", m.update(box(-275, 0), 0, opts, panel) == box(-280));
    opts.screen = false;
    m.reset(box(-250, 0));
    check("screen disabled", m.update(box(-275, 0), 0, opts, panel) == box(-275));

    const std::array diagonal{Surface{{100, 100, 180, 180}, 7, Kind::outer}};
    opts.corners = true;
    m.reset(box(8, 18));
    check("corner pair diagonal", m.update(box(15, 26), 0, opts, diagonal) == box(20, 30));
    m.reset(box(8, 94));
    check("corner aligns adjacent edge endpoints", m.update(box(15, 97), 0, opts, diagonal) == box(20, 100));
    m.reset(box(8, -20));
    check("no distant corner", m.update(box(15, -18), 0, opts, diagonal) == box(15, -18));
    const std::array split{Surface{{100, 180, 180, 260}, 8, Kind::outer},
                           Surface{{260, 100, 340, 180}, 9, Kind::outer}};
    m.reset(box(8, 18));
    check("no corner from two windows", m.update(box(15, 26), 0, opts, split) == box(15, 26));
    opts.corners = false;
    m.reset(box(8, 18));
    check("corner disabled", m.update(box(15, 26), 0, opts, diagonal) == box(15, 26));

    opts.outer = true;
    m.reset(box(5, 300));
    check("outer needs perpendicular overlap", m.update(box(15, 300), 0, opts, wall) == box(15, 300));
    const std::array ties{Surface{{104, -60, 244, 180}, 9, Kind::outer},
                          Surface{{100, -60, 260, 180}, 4, Kind::outer}};
    m.reset(box(5));
    check("closest candidate", m.update(box(15), 0, opts, ties) == box(20));
    check("retain valid lock across competing candidate", m.update(box(19), 0, opts, ties) == box(20));
    check("drop disappeared or minimized candidate", m.update(box(19), 0, opts, {}) == box(19));
    const std::array ordered{Surface{{104, -60, 244, 180}, 9, Kind::outer},
                             Surface{{-300, -100, 103, 200}, 4, Kind::work}};
    opts.screen = true;
    m.reset(box(10));
    check("shorter correction precedes preference", m.update(box(19), 0, opts, ordered) == box(23));
    const std::array equalLeft{Surface{{100, -30, 240, 120}, 3, Kind::outer},
                               Surface{{100, -100, 300, 200}, 2, Kind::work}};
    m.reset(box(6));
    check("screen versus outer same correction", m.update(box(19), 0, opts, equalLeft) == box(20));
    check("priority visible on crossing direction", m.update(box(22), 0, opts, equalLeft) == box(20));

    const auto start = box(1, 2);
    const auto moved = intent(start, -18, 32, 0);
    check("move preserves size", moved == box(-17, 34));
    check("intent begins at original anchor", intent(start, 0, 0, 0) == start);
    check("top-left resize fixed opposing side", intent(start, -14, -26, left | top) == Rect{-13, -24, 81, 72});
    check("right resize keeps top/bottom/left", intent(start, 33, 28, right) == Rect{1, 2, 114, 72});
    m.reset({0,0,84,70});
    check("resize correction fixes opposing boundary",
          m.update({0,0,96,70}, right, opts, wall) == Rect{0,0,100,70});
    m.reset({0,0,84,70});
    check("fixed edge does not magnetize", m.update({0,0,96,70}, top, opts, wall) == Rect{0,0,96,70});
    m.reset(box(5));
    check("explicit bypass releases all forces", m.update(box(16), 0, opts, wall) == box(20) &&
        m.update(box(18), 0, opts, wall, true) == box(18) &&
        m.update(box(18), 0, opts, wall) == box(18) &&
        m.update(box(19), 0, opts, wall) == box(20));

    Speed speed;
    check("speed threshold default", !speed.update(5, 0, .01, 26) && speed.update(20, 0, .01, 26));
    for (int i = 0; i < 2; ++i) speed.update(0, 0, .01, 26);
    check("speed hysteresis", speed.update(0, 0, .01, 26));
    for (int i = 0; i < 15; ++i) speed.update(0, 0, .01, 26);
    check("low speed recovery", !speed.update(0, 0, .01, 26));
    check("invalid time sample resets", !speed.update(400, 0, 0.32, 26));
    check("low threshold", speed.update(8, 0, .01, 0));
    speed.reset();
    check("high threshold", !speed.update(8, 0, .01, 100));

    bool continuous = true;
    for (int i = 0; i < 1000; ++i) {
        m.reset(box(5));
        continuous &= m.update(box(15), 0, opts, wall) == box(20);
        continuous &= m.update(box(19), 0, opts, wall) == box(20);
        continuous &= m.update(box(22), 0, opts, wall) == box(20);
        continuous &= m.update(box(27), 0, opts, wall) == box(27);
        continuous &= m.update(box(35), 0, opts, {}) == box(35);
    }
    check("1000 operations across lock, crossing, release", continuous);
}

std::string read(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}
void write(const std::filesystem::path& path, std::string_view bytes) {
    std::ofstream file(path, std::ios::binary);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

void settingsTests(const std::filesystem::path& root) {
    const auto folder = root / (L"INI 試験 " + std::to_wstring(GetCurrentProcessId()));
    if (!std::filesystem::create_directory(folder)) {
        check("create temporary Unicode directory", false);
        return;
    }
    const auto path = folder / "Window_Magnet.ini";
    Settings s;
    check("missing INI safe defaults", loadSettings(path.wstring(), s) == 0 && s.firstRun && s.enabled &&
          s.magnet.range == 15 && s.magnet.attraction == 75 && s.magnet.repulsion == 15 &&
          !s.autoStart && s.resizes && s.moves && s.fast && s.modifier == Modifier::shift);
    s.firstRun = false;
    check("initial save", saveSettings(path.wstring(), s) == 0);
    check("UTF-8 BOM and FirstRun", read(path).starts_with("\xef\xbb\xbf[General]\r\n") &&
          read(path).find("FirstRun=0\r\n") != std::string::npos);
    const auto fixture = std::string("\xef\xbb\xbf") +
        "[General]\r\nEnabled=0\r\nFirstRun=0\r\nFuture=Keep\r\n"
        "[Magnet]\r\nAttractionPixels=bad\r\nRepulsionForce=1\r\n"
        "[Operation]\r\nEnableMove=5\r\nTemporaryDisableKey=alt\r\n"
        "[Exclusions]\r\nCount=4\r\nExe1=検証.exe\r\nExe2=検証.EXE\r\n"
        "Exe3=folder\\app.exe\r\nExe4=OTHER.EXE\r\nExeNote=keep\r\n"
        "[Other]\r\nAttractionForce=private\r\n@raw text\r\n";
    write(path, fixture);
    check("partially invalid INI", loadSettings(path.wstring(), s) == 0 && !s.enabled && !s.firstRun &&
          s.magnet.range == 15 && s.magnet.repulsion == 1 && s.magnet.attraction == 75 &&
          s.moves && s.modifier == Modifier::alt);
    check("case-insensitive complete exclusion", s.exclusions.size() == 2 && isExcluded(s, L"検証.EXE") &&
          isExcluded(s, L"other.exe") && !isExcluded(s, L"another.exe") &&
          !appendExclusion(s, L"OTHER.exe") && !appendExclusion(s, L"folder\\bad.exe"));
    s.exclusions.erase(s.exclusions.begin());
    s.magnet.range = 100;
    s.magnet.attraction = 0;
    check("save new settings and exclusion sequence", saveSettings(path.wstring(), s) == 0);
    const auto edited = read(path);
    check("unknown entries and sections preserved", edited.find("Future=Keep") != edited.npos &&
          edited.find("ExeNote=keep") != edited.npos && edited.find("[Other]\r\nAttractionForce=private\r\n@raw text") != edited.npos);
    check("unused numbered list entries removed", edited.find("Exe2=") == edited.npos &&
          edited.find("Exe1=OTHER.EXE") != edited.npos);
    check("load changes accurately", loadSettings(path.wstring(), s) == 0 && s.magnet.range == 100 &&
          s.magnet.attraction == 0 && s.magnet.repulsion == 1 && s.exclusions.size() == 1);
    HANDLE locked = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    s.magnet.repulsion = 100;
    check("locked INI preserves previous bytes", locked != INVALID_HANDLE_VALUE &&
          saveSettings(path.wstring(), s) != 0 && read(path) == edited);
    if (locked != INVALID_HANDLE_VALUE) CloseHandle(locked);
    check("readonly INI setup", SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_READONLY) != FALSE);
    check("readonly INI preserves previous bytes", saveSettings(path.wstring(), s) != 0 && read(path) == edited);
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    write(path, "\xef\xbb\xbf\xff");
    check("invalid UTF8 preserved on failure", loadSettings(path.wstring(), s) != 0 &&
          saveSettings(path.wstring(), s) != 0 && read(path) == "\xef\xbb\xbf\xff");
    write(path, fixture);
    bool missingFont = false;
    check("v1.0.0 INI reads with 11 pt default", loadSettings(path.wstring(), s, &missingFont) == 0 &&
          missingFont && s.fontSizePt == fontDefault && s.magnet.repulsion == 1);
    check("v1.0.0 backfill only inserts the Interface section", backfillFontSetting(path.wstring()) == 0 &&
          read(path) == fixture + "\r\n[Interface]\r\nFontSizePt=11\r\n");
    write(path, "[Interface]\r\nUnknown=preserve\r\n[Magnet]\r\nRepulsionForce=7\r\n");
    check("backfill merges into an existing Interface section", backfillFontSetting(path.wstring()) == 0 &&
          read(path).find("[Interface]\r\nFontSizePt=11\r\nUnknown=preserve\r\n[Magnet]") != std::string::npos);
    for (const int pt : {9, 10, 11, 12, 13, 14}) {
        s.fontSizePt = pt;
        check("supported points save and reload", saveSettings(path.wstring(), s) == 0 &&
              loadSettings(path.wstring(), s, &missingFont) == 0 && !missingFont && s.fontSizePt == pt);
    }
    write(path, "[Interface]\r\nFontSizePt=14.0\r\n[Magnet]\r\nRepulsionForce=7\r\n");
    check("noninteger font falls back without resetting other settings", loadSettings(path.wstring(), s) == 0 &&
          s.fontSizePt == fontDefault && s.magnet.repulsion == 7);
    write(path, "[Interface]\r\nFontSizePt=15\r\n");
    check("font maximum is enforced on load", loadSettings(path.wstring(), s) == 0 && s.fontSizePt == fontDefault);
    write(path, "[Interface]\r\nFontSizePt=8\r\n");
    check("font minimum is enforced on load", loadSettings(path.wstring(), s) == 0 && s.fontSizePt == fontDefault);
    write(path, fixture);
    check("restore copy reloads historic values", loadSettings(path.wstring(), s) == 0 &&
          s.magnet.range == 15 && s.exclusions.size() == 2);
    write(path, "[General]\nEnabled=0\n[GENERAL]\nEnabled=1\n[MAGNET]\nAttractionForce=100\n");
    check("case-insensitive first occurrence", loadSettings(path.wstring(), s) == 0 && !s.enabled && s.magnet.attraction == 100);
    check("duplicate normalize without loss of known values", saveSettings(path.wstring(), s) == 0 &&
          loadSettings(path.wstring(), s) == 0 && !s.enabled && s.magnet.attraction == 100);
    write(path, "[Magnet]\r\nRepulsionForce=15\r\nExtra=Keep\r\n");
    check("legacy INI defaults to OFF", loadSettings(path.wstring(), s) == 0 &&
          !s.magnet.disableRepulsion && s.magnet.effectiveRepulsion() == 15);
    for (const char* invalid : {"-1", "2", "bad", ""}) {
        write(path, std::string("[Magnet]\r\nRepulsionForce=15\r\nDisableRepulsion=") + invalid + "\r\n");
        check("invalid INI flag defaults to OFF", loadSettings(path.wstring(), s) == 0 &&
              !s.magnet.disableRepulsion && s.magnet.effectiveRepulsion() == 15);
    }
    write(path, "[Magnet]\r\nExtra=Keep\r\n");
    for (const int configured : {0, 1, 15, 50, 100}) {
        s.magnet.repulsion = configured;
        s.magnet.disableRepulsion = true;
        check("ON round-trips with saved force and preserves encoding and unknown keys",
              saveSettings(path.wstring(), s) == 0 && loadSettings(path.wstring(), s) == 0 &&
              s.magnet.disableRepulsion && s.magnet.repulsion == configured && !s.magnet.effectiveRepulsion() &&
              read(path).starts_with("\xef\xbb\xbf") && read(path).find("Extra=Keep") != std::string::npos);
    }
    check("failed saves removed own temporary files", std::distance(std::filesystem::directory_iterator(folder),
          std::filesystem::directory_iterator()) == 1);
    std::filesystem::remove(path);
    std::filesystem::remove(folder);
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    geometryTests();
    attractionOnlyTests();
    settingsTests(argv[1]);
    std::printf("core: pass=%u fail=%u\n", good, bad);
    return bad ? 1 : 0;
}
