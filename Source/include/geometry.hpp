#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace wm {
struct Rect {
    int left{}, top{}, right{}, bottom{};
    int width() const { return right - left; }
    int height() const { return bottom - top; }
    bool operator==(const Rect&) const = default;
};

enum Edge : unsigned { left = 1, top = 2, right = 4, bottom = 8, all = 15 };
enum class Kind : unsigned { work, screen, outer, inner, corner };
struct Surface {
    Rect rect;
    std::uintptr_t id;
    Kind kind;
    unsigned edges = all;
};
struct Guide {
    std::uintptr_t id{};
    Kind kind{};
};
struct MagnetOptions {
    int range = 15;
    int attraction = 75;
    int repulsion = 15;
    bool screen = true;
    bool outer = true;
    bool inner = false;
    bool corners = false;
    bool disableRepulsion = false;

    int effectiveRepulsion() const { return disableRepulsion ? 0 : repulsion; }
};

int distance(int range, int percent);
Rect intent(Rect start, int dx, int dy, unsigned sizing);
struct NativeMotion {
    bool valid{};
    unsigned edges{};
};
NativeMotion nativeMotion(Rect before, Rect after, unsigned hint, unsigned prior,
                          bool resizable, int dx, int dy);

class Magnet {
public:
    void reset(Rect raw);
    Rect update(Rect raw, unsigned sizing, const MagnetOptions& options,
                std::span<const Surface> surfaces, bool bypass = false);
    std::array<Guide, 2> guides() const;
private:
    struct Boundary {
        std::uintptr_t owner{};
        Kind kind{};
        unsigned edge{};
        unsigned endpoint{};
        int position{};
        int blocking{};
        bool operator==(const Boundary&) const = default;
    };
    struct Candidate {
        Boundary x{}, y{};
        int dx{}, dy{}, cost{};
        bool repel{};
    };
    struct Lock {
        Candidate candidate{};
        int sideX{}, sideY{};
        bool valid{};
    };

    Rect previous_{};
    Lock locks_[3]{};
    Lock suppressed_[3]{};
    std::vector<Candidate> choices_;
};

class Speed {
public:
    bool update(int dx, int dy, double seconds, int threshold);
    void reset();
private:
    double smooth_{};
    double slowTime_{};
    bool fast_{};
};
}
