#include "geometry.hpp"
#include <algorithm>
#include <cmath>
#include <tuple>

namespace wm {
namespace {
int side(int n) { return (n > 0) - (n < 0); }

int position(Rect rect, unsigned edge) {
    switch (edge) {
    case left: return rect.left;
    case top: return rect.top;
    case right: return rect.right;
    default: return rect.bottom;
    }
}

bool overlap(Rect a, Rect b, bool x) {
    return x ? a.top < b.bottom && b.top < a.bottom
             : a.left < b.right && b.left < a.right;
}

void shift(Rect& rect, unsigned sizing, unsigned edge, int delta) {
    if (!edge || !delta) return;
    if (edge == left || edge == right) {
        if (!sizing || edge == left) rect.left += delta;
        if (!sizing || edge == right) rect.right += delta;
    } else {
        if (!sizing || edge == top) rect.top += delta;
        if (!sizing || edge == bottom) rect.bottom += delta;
    }
}
}

int distance(int range, int percent) {
    return percent == 0 ? 0 : std::max(1, (range * percent + 50) / 100);
}

Rect intent(Rect start, int dx, int dy, unsigned sizing) {
    if (!sizing || (sizing & left)) start.left += dx;
    if (!sizing || (sizing & right)) start.right += dx;
    if (!sizing || (sizing & top)) start.top += dy;
    if (!sizing || (sizing & bottom)) start.bottom += dy;
    return start;
}

NativeMotion nativeMotion(Rect before, Rect after, unsigned hint, unsigned prior,
                          bool resizable, int dx, int dy) {
    if (before == after) return {};
    const bool move = before.width() == after.width() && before.height() == after.height();
    const auto compatible = [](unsigned value) {
        return value && (value & (left | right)) != (left | right) &&
               (value & (top | bottom)) != (top | bottom);
    };
    unsigned edges = 0;
    if (!move) {
        unsigned changed = 0;
        if (before.left != after.left) changed |= left;
        if (before.top != after.top) changed |= top;
        if (before.right != after.right) changed |= right;
        if (before.bottom != after.bottom) changed |= bottom;
        edges = prior | changed;
        if (!resizable || !compatible(edges)) return {};
        // A dependent size change must not turn an ambiguous side resize into a corner.
        const bool corner = (edges & (left | right)) && (edges & (top | bottom));
        if (corner && hint && (edges & ~hint)) return {};
    }
    const auto follows = [](int native, int pointer) {
        return !native || (pointer && ((native < 0) == (pointer < 0)) &&
                           std::abs(native) <= 3 * std::abs(pointer) + 12);
    };
    const int x = move || (edges & left) ? after.left - before.left : after.right - before.right;
    const int y = move || (edges & top) ? after.top - before.top : after.bottom - before.bottom;
    return {follows(x, dx) && follows(y, dy), edges};
}

void Magnet::reset(Rect raw) {
    previous_ = raw;
    for (auto& lock : locks_) lock = {};
    for (auto& lock : suppressed_) lock = {};
}

Rect Magnet::update(Rect raw, unsigned sizing, const MagnetOptions& options,
                    std::span<const Surface> surfaces, bool bypass) {
    const int attraction = distance(options.range, options.attraction);
    const int repulsion = distance(options.range, options.effectiveRepulsion());
    if (bypass || (!attraction && !repulsion)) {
        reset(raw);
        return raw;
    }

    choices_.clear();
    const auto usable = [sizing](unsigned edge) { return !sizing || (sizing & edge); };
    const auto error = [](Rect rect, const Boundary& b) {
        return b.edge ? position(rect, b.edge) - b.position : 0;
    };
    const auto same = [](const Candidate& a, const Candidate& b) {
        return a.x == b.x && a.y == b.y;
    };
    const auto slot = [](const Candidate& item) {
        return item.x.edge ? (item.y.edge ? 2 : 0) : 1;
    };
    const auto make = [&](Boundary x, Boundary y) {
        Candidate item{x, y, -error(raw, x), -error(raw, y)};
        item.cost = std::max(std::abs(item.dx), std::abs(item.dy));
        if (item.cost <= std::max(attraction, repulsion)) choices_.push_back(item);
    };

    constexpr unsigned horizontal[]{left, right};
    constexpr unsigned vertical[]{top, bottom};
    constexpr unsigned edges[]{left, top, right, bottom};
    constexpr unsigned opposites[]{right, bottom, left, top};
    for (const auto& surface : surfaces) {
        const Rect target = surface.rect;
        const bool screen = surface.kind == Kind::work || surface.kind == Kind::screen;
        for (unsigned i = 0; i < 4; ++i) {
            const auto edge = edges[i];
            const bool x = edge == left || edge == right;
            if (!usable(edge) || !overlap(raw, target, x)) continue;
            const int inward = edge == left || edge == top ? 1 : -1;
            const auto add = [&](Kind kind, unsigned endpoint, int blocking) {
                if (!(surface.edges & endpoint)) return;
                Boundary boundary{surface.id, kind, edge, endpoint, position(target, endpoint), blocking};
                if (x) make(boundary, {});
                else make({}, boundary);
            };
            if (screen && options.screen) add(surface.kind, edge, -inward);
            if (!screen && options.outer) add(Kind::outer, opposites[i], -inward);
            if (!screen && options.inner) add(Kind::inner, edge, inward);
        }
        if (screen || !options.corners) continue;
        for (auto x : horizontal) for (auto tx : horizontal) {
            if (!usable(x)) continue;
            for (auto y : vertical) for (auto ty : vertical) {
                if (!usable(y) || (x == tx && y == ty)) continue;
                // A corner must face a neighboring rectangle along at least one axis.
                if (overlap(raw, target, true) && overlap(raw, target, false)) {
                    const int intersectionX = std::min(raw.right, target.right) - std::max(raw.left, target.left);
                    const int intersectionY = std::min(raw.bottom, target.bottom) - std::max(raw.top, target.top);
                    const int reach = std::max(attraction, repulsion);
                    if ((x == tx || intersectionX > reach) && (y == ty || intersectionY > reach)) continue;
                }
                make({surface.id, Kind::corner, x, tx, position(target, tx),
                      x == tx ? 0 : (x == right ? 1 : -1)},
                     {surface.id, Kind::corner, y, ty, position(target, ty),
                      y == ty ? 0 : (y == bottom ? 1 : -1)});
            }
        }
    }

    if (options.disableRepulsion) {
        for (auto& lock : locks_) if (lock.candidate.repel) lock = {};
        for (auto& lock : suppressed_) if (lock.candidate.repel) lock = {};
    }

    const auto ranking = [](const Candidate& item) {
        const auto& b = item.x.edge ? item.x : item.y;
        return std::tuple(item.cost, b.kind, b.position, b.owner, b.edge, b.endpoint, item.y.position);
    };
    Candidate selected[3]{};
    bool found[3]{};
    bool retained[3]{};
    for (auto item : choices_) {
        const int index = slot(item);
        auto& lock = locks_[index];
        auto& suppressed = suppressed_[index];
        const int px = error(previous_, item.x), py = error(previous_, item.y);
        const int cx = -item.dx, cy = -item.dy;
        const auto resisted = [repulsion](const Boundary& b, int prior, int current, bool held) {
            return b.blocking && (held || prior * b.blocking <= 0) &&
                   current * b.blocking > 0 && current * b.blocking <= repulsion;
        };
        const bool held = lock.valid && same(item, lock.candidate);
        const bool holdRepulsion = held && lock.candidate.repel;
        const bool repel = repulsion && item.cost <= repulsion &&
            (resisted(item.x, px, cx, holdRepulsion) || resisted(item.y, py, cy, holdRepulsion));
        const auto crossed = [](int prior, int current, unsigned edge) {
            return edge && current && (prior == 0 || side(prior) != side(current));
        };
        const int oldCost = std::max(std::abs(px), std::abs(py));
        const bool approaching = item.cost < oldCost ||
            (item.cost == oldCost && std::abs(cx) + std::abs(cy) < std::abs(px) + std::abs(py));
        const bool steady = cx == px && cy == py;
        const bool onEntrySide = (!cx || side(cx) == lock.sideX || !item.x.edge) &&
                                 (!cy || side(cy) == lock.sideY || !item.y.edge);
        const bool heldAttraction = held && !holdRepulsion && onEntrySide && (steady || approaching);
        const bool attract = attraction && item.cost <= attraction &&
            (heldAttraction || (approaching && !crossed(px, cx, item.x.edge) && !crossed(py, cy, item.y.edge)));
        if (suppressed.valid && same(item, suppressed.candidate) && !repel) {
            const auto returned = [](int prior, int current, int entry) {
                return entry && side(current) == entry && side(prior) != entry &&
                       std::abs(current - prior) >= 2;
            };
            if (returned(px, cx, suppressed.sideX) || returned(py, cy, suppressed.sideY)) {
                suppressed = {};
            } else if (!approaching || std::abs(cx - px) + std::abs(cy - py) < 2) {
                continue;
            }
        }
        if (!attract && !repel) continue;
        item.repel = repel;
        if (retained[index] && !held) continue;
        if (!found[index] || (held && !retained[index]) || ranking(item) < ranking(selected[index])) {
            selected[index] = item;
            found[index] = true;
            retained[index] = held;
        }
    }

    if (found[2]) {
        for (int axis = 0; axis < 2; ++axis) {
            if (!found[axis]) continue;
            if ((retained[axis] && !retained[2]) ||
                (retained[axis] == retained[2] && ranking(selected[axis]) <= ranking(selected[2]))) {
                found[2] = false;
                break;
            }
        }
        if (found[2]) found[0] = found[1] = false;
    }

    Rect result = raw;
    for (int i = 0; i < 3; ++i) {
        auto& lock = locks_[i];
        auto& suppressed = suppressed_[i];
        if (suppressed.valid && std::max(std::abs(error(raw, suppressed.candidate.x)),
                std::abs(error(raw, suppressed.candidate.y))) > options.range + 2) suppressed = {};
        if (lock.valid && (!found[i] || !same(lock.candidate, selected[i]))) {
            suppressed = lock;
            lock = {};
        }
        if (!found[i]) continue;
        const auto& item = selected[i];
        if (!lock.valid) {
            lock = {item, side(error(previous_, item.x)), side(error(previous_, item.y)), true};
        } else {
            lock.candidate = item;
        }
        if (suppressed.valid && same(item, suppressed.candidate)) suppressed = {};
        shift(result, sizing, item.x.edge, item.dx);
        shift(result, sizing, item.y.edge, item.dy);
    }
    previous_ = raw;
    return result;
}

std::array<Guide, 2> Magnet::guides() const {
    std::array<Guide, 2> result{};
    for (const auto& lock : locks_) {
        if (!lock.valid) continue;
        const auto& c = lock.candidate;
        if (c.dx) result[0] = {c.x.owner, c.x.kind};
        if (c.dy) result[1] = {c.y.owner, c.y.kind};
    }
    return result;
}

bool Speed::update(int dx, int dy, double seconds, int threshold) {
    if (seconds <= 0 || seconds > 0.25) {
        reset();
        return false;
    }
    const double limit = 200.0 + 18.0 * threshold;
    const double measured = std::hypot(static_cast<double>(dx), static_cast<double>(dy))
                            / std::max(seconds, 0.004);
    const double weight = seconds / (0.038 + seconds);
    smooth_ += (measured - smooth_) * weight;
    if (smooth_ >= limit || measured > limit * 2.0) {
        fast_ = true;
        slowTime_ = 0;
    } else if (smooth_ < limit * 0.70) {
        slowTime_ += seconds;
        if (slowTime_ >= 0.06) fast_ = false;
    } else {
        slowTime_ = 0;
    }
    return fast_;
}

void Speed::reset() {
    smooth_ = 0;
    slowTime_ = 0;
    fast_ = false;
}
}
