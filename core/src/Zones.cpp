#include "ctrleda/core/Zones.h"

#include <atomic>
#include <exception>
#include <mutex>
#include <thread>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <functional>
#include <map>
#include <numeric>
#include <set>

#include "ctrleda/core/Copper.h"
#include "ctrleda/core/CustomRules.h"
#include "clipper2/clipper.h"

namespace ctrleda::core {
namespace {
// Whether any pad says itself how a pour meets it.
bool padsSay(const Board& board) {
    return std::any_of(board.footprints.begin(), board.footprints.end(), [](const Footprint& part) {
        return std::any_of(part.pads.begin(), part.pads.end(), [](const Pad& pad) { return pad.pour.has_value(); });
    });
}
}  // namespace

namespace {


// Poured copper is worked out as polygons, as KiCad does: the area of the zone, less what it must keep
// away from, each grown by its clearance; the piece that is left is opened by half the narrowest copper,
// so that nothing thinner stays. The copper is written as strokes of that width: along the outline of
// every piece and in rows across it, so that its edge is the smooth outline itself.
using Clipper2Lib::Path64;
using Clipper2Lib::Paths64;
using Clipper2Lib::Point64;

constexpr double kArc = 5'000;      // nm: the most a curve cut into straight pieces stands off the true curve (as KiCad)
constexpr double kMargin = 6'000;   // nm: added to every distance kept, so that the straight pieces never come closer

Point64 at(Vec2 p) { return Point64(static_cast<int64_t>(std::llround(p.x)), static_cast<int64_t>(std::llround(p.y))); }
Path64 pathOf(const std::vector<Point>& polygon) {
    Path64 path;
    for (Point p : polygon) path.push_back(Point64(p.x, p.y));
    return path;
}

// Shapes grown by distances, put together by distance so that each distance is grown in one go.
struct Grower {
    struct Group {
        std::vector<std::vector<Vec2>> convex;   // points, lines and rectangles, counter-clockwise
        Paths64 closed;                          // other outlines, grown with round corners
    };
    std::map<int64_t, Group> groups;  // by the distance grown, in nm

    // The shape grown by `grow`: everything within `grow` of it (and a margin more).
    void add(const Shape& shape, double grow) {
        if (shape.kind == Shape::Kind::Capsule) {
            Group& group = groups[std::llround(shape.r + grow + kMargin)];
            group.convex.push_back({shape.a});
            if (std::hypot(shape.b.x - shape.a.x, shape.b.y - shape.a.y) > 1) group.convex.back().push_back(shape.b);
        } else if (shape.kind == Shape::Kind::Rect) {
            // A rectangle with round corners is the rectangle inside them grown by their radius.
            const double r = std::min({shape.r, (shape.b.x - shape.a.x) / 2, (shape.b.y - shape.a.y) / 2});
            const Vec2 low{shape.a.x + r, shape.a.y + r}, high{shape.b.x - r, shape.b.y - r};
            Group& group = groups[std::llround(r + grow + kMargin)];
            std::vector<Vec2>& corners = group.convex.emplace_back();
            for (const Vec2 corner : {low, Vec2{high.x, low.y}, high, Vec2{low.x, high.y}}) {
                if (corners.empty() || std::hypot(corner.x - corners.back().x, corner.y - corners.back().y) > 1) corners.push_back(corner);
            }
            if (corners.size() > 1 && std::hypot(corners.front().x - corners.back().x, corners.front().y - corners.back().y) <= 1) corners.pop_back();
        } else if (shape.points.size() >= 3) {
            Group& group = groups[std::llround(grow + kMargin)];
            Path64 path;
            for (Vec2 p : shape.points) path.push_back(at(p));
            if (Clipper2Lib::Area(path) < 0) std::reverse(path.begin(), path.end());
            group.closed.push_back(path);
        }
    }
    // A polygon grown by `grow`.
    void add(const Path64& polygon, double grow) {
        if (polygon.size() < 3) return;
        Path64 path = polygon;
        if (Clipper2Lib::Area(path) < 0) std::reverse(path.begin(), path.end());
        groups[std::llround(grow + kMargin)].closed.push_back(path);
    }
    // A point, a line or a convex outline grown by `r` is the outline moved out with an arc around each corner. It is
    // written down here; Clipper would put all of them together first, which for the tracks of a board takes as long as
    // cutting them out of the pour does, and that puts them together anyway.
    static Path64 grownConvex(const std::vector<Vec2>& corners, double r) {
        // The arcs stand off the true ones by kArc at the most, as Clipper's.
        const double turn = 2 * std::acos(1 - std::min(kArc, r / 4) / r);
        const std::size_t n = corners.size();
        Path64 out;
        const auto direction = [&](std::size_t from) {
            const Vec2 a = corners[from % n], b = corners[(from + 1) % n];
            return std::atan2(b.y - a.y, b.x - a.x);
        };
        constexpr double kPi = 3.14159265358979323846;
        for (std::size_t i = 0; i < n; ++i) {
            const double start = n == 1 ? 0 : direction(i + n - 1) - kPi / 2;
            double sweep = n == 1 ? 2 * kPi : direction(i) - kPi / 2 - start;
            while (sweep < 0) sweep += 2 * kPi;
            while (sweep > 2 * kPi) sweep -= 2 * kPi;
            const int steps = std::max(1, static_cast<int>(std::ceil(sweep / turn)));
            for (int k = 0; k < steps + (n == 1 ? 0 : 1); ++k) {
                const double angle = start + sweep * k / steps;
                const Point64 p = at({corners[i].x + r * std::cos(angle), corners[i].y + r * std::sin(angle)});
                if (out.empty() || out.back() != p) out.push_back(p);
            }
        }
        return out;
    }
    // Everything grown. The pieces may lie over each other: to be used with FillRule::NonZero.
    Paths64 result() const {
        Paths64 all;
        for (const auto& [delta, group] : groups) {
            for (const std::vector<Vec2>& corners : group.convex) {
                if (delta > 0) all.push_back(grownConvex(corners, static_cast<double>(delta)));
            }
            if (group.closed.empty()) continue;
            Clipper2Lib::ClipperOffset offset(2.0, kArc);
            offset.AddPaths(group.closed, Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Polygon);
            Paths64 grown;
            offset.Execute(static_cast<double>(delta), grown);
            all.insert(all.end(), grown.begin(), grown.end());
        }
        return all;
    }
};

// How far a point is from the nearest side of the paths.
double distanceToPaths(Vec2 p, const Paths64& paths) {
    double best = 1e300;
    for (const Path64& path : paths) {
        for (std::size_t i = 0; i < path.size(); ++i) {
            const Point64& a = path[i];
            const Point64& b = path[(i + 1) % path.size()];
            best = std::min(best, pointSegmentDistance(p, {static_cast<double>(a.x), static_cast<double>(a.y)}, {static_cast<double>(b.x), static_cast<double>(b.y)}));
        }
    }
    return best;
}

// Whether a point is inside a piece: inside its outline and outside its holes.
bool insidePiece(Vec2 p, const Paths64& piece) {
    int inside = 0;
    const Point64 q = at(p);
    for (const Path64& path : piece) {
        if (Clipper2Lib::PointInPolygon(q, path) != Clipper2Lib::PointInPolygonResult::IsOutside) inside ^= 1;
    }
    return inside != 0;
}

// `copper` is that of the board without its pours. `poured`: the copper of the zones poured before this one in the same
// pass, as polygons, by zone. Of the other zones only those on the layer of this one are looked at: the layers are poured
// side by side.
void fillZone(Board& board, std::size_t index, bool keepLoosePieces, const std::vector<CopperItem>& copper, std::vector<Paths64>& poured) {
    Zone& zone = board.zones[index];
    zone.fill.clear();
    zone.filled.clear();
    const bool boardOutline = board.outline.size() >= 3;
    const std::vector<Point>& area = zone.outline.size() >= 3 ? zone.outline : board.outline;
    if (area.size() < 3 || zone.minWidth <= 0 || zone.layer < 0 || zone.layer >= board.copperLayers) {
        return;
    }
    const double radius = static_cast<double>(zone.minWidth) / 2;
    const double edge = static_cast<double>(std::max(board.rules.edgeClearance, zone.edgeClearance));
    const auto inset = [&](const Paths64& paths, double by) {
        return Clipper2Lib::InflatePaths(paths, -by, Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Polygon, 2.0, kArc);
    };

    // Where copper may be: the zone, inside the board and away from its edge.
    Paths64 region = Clipper2Lib::Union(Paths64{pathOf(area)}, Clipper2Lib::FillRule::EvenOdd);
    if (&area == &board.outline && !zone.solid) {
        region = inset(region, edge + kMargin);
    } else if (boardOutline && !zone.solid) {
        region = Clipper2Lib::Intersect(region, inset(Paths64{pathOf(board.outline)}, edge + kMargin), Clipper2Lib::FillRule::NonZero);
    }

    // What it keeps away from, each grown by its distance. Copper drawn as it is (solid) stops only at its own outline.
    // Only what comes near the zone counts: its box, widened by the widest distance kept.
    const Clipper2Lib::Rect64 zoneBox = Clipper2Lib::GetBounds(region);
    Coord widest = std::max({board.widestClearance(), toCoord(customRulesOf(board).widest("clearance")), board.rules.holeClearance, board.rules.edgeClearance, zone.edgeClearance, zone.thermalGap});
    for (const NetClass& rules : board.rules.classes) widest = std::max(widest, rules.coplanarGap);
    for (const CopperItem& item : copper) widest = std::max(widest, ownClearance(board, item).value_or(0));
    const double reachOut = 1e6 + 2 * static_cast<double>(widest) + 10 * radius;
    const auto near = [&](Vec2 low, Vec2 high) {
        return high.x >= static_cast<double>(zoneBox.left) - reachOut && low.x <= static_cast<double>(zoneBox.right) + reachOut &&
               high.y >= static_cast<double>(zoneBox.top) - reachOut && low.y <= static_cast<double>(zoneBox.bottom) + reachOut;
    };
    const auto nearPath = [&](const Path64& path) {
        const Clipper2Lib::Rect64 b = Clipper2Lib::GetBounds(path);
        return near({static_cast<double>(b.left), static_cast<double>(b.top)}, {static_cast<double>(b.right), static_cast<double>(b.bottom)});
    };
    const auto joinOf = [&](const CopperItem& item) { return padJoinOf(board, index, item); };
    // The clearance a rule with conditions asks between this pour and a piece of copper. (Rules that name only nets
    // are in the clearances of the board already; the others are asked for each piece.)
    const CustomRules& custom = customRulesOf(board);
    const auto ruled = [&](const CopperItem& item, Coord otherwise) {
        if (!custom.has("clearance")) return otherwise;
        CopperItem own = item;
        own.kind = CopperItem::Kind::Zone, own.index = static_cast<int>(index), own.net = zone.net, own.layer = zone.layer, own.padIndex = -1;
        const RuleItem a = ruleItem(own), b = ruleItem(item);
        const RuleConstraint* rule = custom.find(board, "clearance", a, &b, zone.layer);
        return rule && rule->min ? toCoord(*rule->min) : otherwise;
    };
    Grower away;
    if (!zone.solid) {
        for (const Shape& hole : mechanicalHoles(board)) {
            if (near(hole.min(), hole.max())) away.add(hole, static_cast<double>(board.rules.holeClearance));
        }
        for (const std::vector<Point>& cutout : board.cutouts) {
            if (cutout.size() >= 3) away.add(pathOf(cutout), edge);
        }
        for (const Keepout& keepout : board.keepouts) {
            if (keepout.copper && (keepout.layer < 0 || keepout.layer == zone.layer) && keepout.outline.size() >= 3) away.add(pathOf(keepout.outline), 0);
        }
        // The copper of zones poured before, of other nets on this layer: their polygons, grown by the widest
        // clearance any of their strokes asks for.
        for (std::size_t other = 0; other < board.zones.size(); ++other) {
            const Zone& before = board.zones[other];
            if (other == index || before.layer != zone.layer || before.net == zone.net || before.fill.empty()) continue;
            const auto stroke = [&](const std::pair<Point, Point>& line) { return Shape::capsule(toVec(line.first), toVec(line.second), static_cast<double>(before.minWidth) / 2); };
            CopperItem all;
            all.kind = CopperItem::Kind::Zone, all.index = static_cast<int>(other), all.net = before.net, all.layer = before.layer;
            all.shape = stroke(before.fill.front());
            Coord gap = std::max(zone.clearance, ruled(all, board.clearanceBetween(zone.net, before.net, zone.layer)));
            if (!board.ruleAreas.empty()) {
                gap = zone.clearance;
                for (const auto& line : before.fill) gap = std::max(gap, board.clearanceAround(zone.net, before.net, stroke(line), zone.layer));
            }
            if (other < poured.size() && !poured[other].empty()) {
                for (const Path64& path : poured[other]) {
                    if (nearPath(path)) away.add(path, static_cast<double>(gap));
                }
            } else {
                for (const auto& line : before.fill) away.add(stroke(line), static_cast<double>(gap));
            }
        }
        for (const CopperItem& item : copper) {
            if (!item.onLayer(zone.layer) || item.kind == CopperItem::Kind::Zone || !near(item.shape.min(), item.shape.max())) continue;
            if (item.net != zone.net || zone.thieving) {
                // An area with a wider clearance around this copper is kept; a tighter one is used for copper wholly inside it.
                const Coord rules = ruled(item, board.clearanceAround(zone.net, item.net, item.shape, zone.layer));
                // Beside a track of a coplanar waveguide the pour stands exactly at its gap, whatever its own clearance is.
                const bool outer = zone.layer == 0 || zone.layer == board.copperLayers - 1;
                const Coord coplanar = outer && item.kind == CopperItem::Kind::Track ? coplanarGapOf(board, item.net) : 0;
                const std::optional<Coord> own = ownClearance(board, item);
                away.add(item.shape, static_cast<double>(own ? *own : std::max(coplanar > 0 ? coplanar : zone.clearance, rules)));
            } else if (item.kind == CopperItem::Kind::Pad && joinOf(item).how == Zone::PadConnection::None) {
                away.add(item.shape, static_cast<double>(board.rules.clearance));
            }
        }
    }
    Paths64 kept = away.result();
    // Thermal relief: around each pad of the net a gap, crossed by four spokes through the middle of the pad.
    if (!zone.solid && (zone.padConnection == Zone::PadConnection::Thermal || customRulesOf(board).has("zone_connection") || padsSay(board))) {
        for (const CopperItem& item : copper) {
            if (item.net != zone.net || !item.onLayer(zone.layer) || item.kind != CopperItem::Kind::Pad) continue;
            const PadJoin join = joinOf(item);
            if (join.how != Zone::PadConnection::Thermal) continue;
            Grower ring;
            ring.add(item.shape, static_cast<double>(join.gap));
            const Vec2 low = item.shape.min(), high = item.shape.max();
            const Vec2 middle{(low.x + high.x) / 2, (low.y + high.y) / 2};
            const double reach = std::max(high.x - low.x, high.y - low.y) / 2 + static_cast<double>(join.gap) + 2 * radius + kMargin;
            const double half = std::max(static_cast<double>(join.spoke) / 2, radius + 1'000);
            const Paths64 spokes{
                {at({middle.x - reach, middle.y - half}), at({middle.x + reach, middle.y - half}), at({middle.x + reach, middle.y + half}), at({middle.x - reach, middle.y + half})},
                {at({middle.x - half, middle.y - reach}), at({middle.x + half, middle.y - reach}), at({middle.x + half, middle.y + reach}), at({middle.x - half, middle.y + reach})}};
            const Paths64 gap = Clipper2Lib::Difference(ring.result(), spokes, Clipper2Lib::FillRule::NonZero);
            kept.insert(kept.end(), gap.begin(), gap.end());
        }
    }
    Paths64 free = Clipper2Lib::Difference(region, kept, Clipper2Lib::FillRule::NonZero);
    // Dots that join nothing: each wholly on free copper.
    if (zone.thieving) {
        const double step = 2 * radius + static_cast<double>(std::max<Coord>(zone.hatchGap, 50'000));
        const Paths64 room = inset(free, radius);
        if (room.empty()) return;
        const Clipper2Lib::Rect64 box = Clipper2Lib::GetBounds(room);
        for (double y = std::ceil(static_cast<double>(box.top) / step) * step; y <= static_cast<double>(box.bottom); y += step) {
            for (double x = std::ceil(static_cast<double>(box.left) / step) * step; x <= static_cast<double>(box.right); x += step) {
                if (!insidePiece({x, y}, room)) continue;
                const Point middle{toCoord(x), toCoord(y)};
                zone.fill.push_back({middle, middle});
                std::vector<Point>& ring = zone.filled.emplace_back();
                for (int k = 0; k < 24; ++k) ring.push_back({toCoord(x + radius * std::cos(k * 3.14159265358979323846 / 12)), toCoord(y + radius * std::sin(k * 3.14159265358979323846 / 12))});
            }
        }
        return;
    }
    // Hatched: square openings on a grid, kept one stroke inside the edges so the border stays whole.
    if (zone.hatched && !zone.solid && zone.hatchGap > 0 && zone.hatchWidth > 0) {
        const double width = static_cast<double>(std::max(zone.hatchWidth, zone.minWidth)), gap = static_cast<double>(zone.hatchGap);
        const double step = width + gap;
        const Paths64 inner = inset(free, width);
        if (!inner.empty()) {
            const Clipper2Lib::Rect64 box = Clipper2Lib::GetBounds(inner);
            // The grid is laid in its own turned frame, anchored at the origin of the board, so it stays put
            // when the outline changes; the box is taken into that frame to know how far it reaches.
            const double turn = zone.hatchAngle * 3.14159265358979323846 / 180.0, c = std::cos(turn), s = std::sin(turn);
            const auto out = [&](double u, double v) { return at({u * c - v * s, u * s + v * c}); };
            double lowU = 1e300, lowV = 1e300, highU = -1e300, highV = -1e300;
            for (const auto& [x, y] : {std::pair{box.left, box.top}, std::pair{box.right, box.top}, std::pair{box.right, box.bottom}, std::pair{box.left, box.bottom}}) {
                const double u = static_cast<double>(x) * c + static_cast<double>(y) * s, v = -static_cast<double>(x) * s + static_cast<double>(y) * c;
                lowU = std::min(lowU, u), highU = std::max(highU, u), lowV = std::min(lowV, v), highV = std::max(highV, v);
            }
            Paths64 openings;
            for (double v = std::floor(lowV / step) * step + width / 2 - step; v < highV; v += step) {
                for (double u = std::floor(lowU / step) * step + width / 2 - step; u < highU; u += step) {
                    openings.push_back({out(u, v), out(u + gap, v), out(u + gap, v + gap), out(u, v + gap)});
                }
            }
            Paths64 cut = Clipper2Lib::Intersect(openings, inner, Clipper2Lib::FillRule::NonZero);
            // Crumbs of openings at the edges stay copper.
            std::erase_if(cut, [&](const Path64& opening) { return std::abs(Clipper2Lib::Area(opening)) < 0.15 * gap * gap; });
            // Copper of the net that lies wholly in an opening would hang on nothing: that opening is left out, and so is
            // one around copper of another net. A pad on spokes gets a ring its spokes end in.
            Grower whole, relief;
            for (const CopperItem& item : copper) {
                if (item.net != zone.net || !item.onLayer(zone.layer) || !near(item.shape.min(), item.shape.max())) continue;
                if (item.kind == CopperItem::Kind::Via) whole.add(item.shape, 0);
                if (item.kind != CopperItem::Kind::Pad) continue;
                const PadJoin join = joinOf(item);
                if (join.how == Zone::PadConnection::Thermal) {
                    const double ring = static_cast<double>(join.gap) + std::max(static_cast<double>(join.spoke), 2 * radius + 2'000);
                    whole.add(item.shape, ring), relief.add(item.shape, ring);
                } else if (join.how != Zone::PadConnection::None) {
                    whole.add(item.shape, 0);
                }
            }
            // Put together first: a piece of a track may lie in an opening its whole track runs through.
            Paths64 enclosed = Clipper2Lib::Union(whole.result(), Clipper2Lib::FillRule::NonZero);
            const Paths64 around = Clipper2Lib::Union(kept, Clipper2Lib::FillRule::NonZero);
            enclosed.insert(enclosed.end(), around.begin(), around.end());
            std::vector<Clipper2Lib::Rect64> boxes;
            for (const Path64& ring : enclosed) boxes.push_back(Clipper2Lib::GetBounds(ring));
            std::erase_if(cut, [&](const Path64& opening) {
                const Clipper2Lib::Rect64 around = Clipper2Lib::GetBounds(opening);
                for (std::size_t i = 0; i < enclosed.size(); ++i) {
                    if (enclosed[i].size() < 3 || !around.Contains(boxes[i])) continue;
                    if (Clipper2Lib::Difference({enclosed[i]}, {opening}, Clipper2Lib::FillRule::NonZero).empty()) return true;
                }
                return false;
            });
            const Paths64 rings = Clipper2Lib::Intersect(relief.result(), free, Clipper2Lib::FillRule::NonZero);
            free = Clipper2Lib::Difference(free, Clipper2Lib::Difference(cut, rings, Clipper2Lib::FillRule::NonZero), Clipper2Lib::FillRule::NonZero);
        }
    }

    // The middle lines of the strokes: the free copper shrunk by half the narrowest copper. What is too
    // narrow for it is gone; every stroke of that width along it stays inside the free copper.
    Clipper2Lib::PolyTree64 pieces;
    {
        Clipper2Lib::ClipperOffset offset(2.0, kArc);
        offset.AddPaths(free, Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Polygon);
        offset.Execute(-(radius + 500), pieces);
    }

    // Each piece with its holes; one that reaches no pad, track or via of the net is left out.
    std::vector<Paths64> kept_pieces;
    std::vector<const Clipper2Lib::PolyPath64*> outers;
    const std::function<void(const Clipper2Lib::PolyPath64&)> walk = [&](const Clipper2Lib::PolyPath64& node) {
        for (std::size_t i = 0; i < node.Count(); ++i) {
            const Clipper2Lib::PolyPath64& child = *node[i];
            if (!child.IsHole()) outers.push_back(&child);
            walk(child);
        }
    };
    walk(pieces);
    for (const Clipper2Lib::PolyPath64* outer : outers) {
        Paths64 piece{outer->Polygon()};
        for (std::size_t i = 0; i < outer->Count(); ++i) piece.push_back((*outer)[i]->Polygon());
        const Clipper2Lib::Rect64 pieceBox = Clipper2Lib::GetBounds(piece.front());
        bool anchored = keepLoosePieces || zone.keepIslands || zone.solid;
        for (std::size_t i = 0; !anchored && i < copper.size(); ++i) {
            const CopperItem& item = copper[i];
            if (item.net != zone.net || !item.onLayer(zone.layer) || item.kind == CopperItem::Kind::Zone) continue;
            const Vec2 low = item.shape.min(), high = item.shape.max();
            const double room = radius + item.shape.r + 1'000;
            if (high.x + room < static_cast<double>(pieceBox.left) || low.x - room > static_cast<double>(pieceBox.right) ||
                high.y + room < static_cast<double>(pieceBox.top) || low.y - room > static_cast<double>(pieceBox.bottom)) continue;
            std::vector<Vec2> probes{{(low.x + high.x) / 2, (low.y + high.y) / 2}};
            if (item.shape.kind == Shape::Kind::Capsule) probes.insert(probes.end(), {item.shape.a, item.shape.b});
            for (Vec2 p : probes) {
                if (insidePiece(p, piece) || distanceToPaths(p, piece) <= radius + item.shape.r + 1'000) {
                    anchored = true;
                    break;
                }
            }
            // A pad or track that only touches the piece with its edge.
            if (!anchored) {
                const Path64& outline = piece.front();
                Clipper2Lib::Rect64 box = Clipper2Lib::GetBounds(outline);
                if (high.x + radius >= static_cast<double>(box.left) && low.x - radius <= static_cast<double>(box.right) &&
                    high.y + radius >= static_cast<double>(box.top) && low.y - radius <= static_cast<double>(box.bottom)) {
                    for (const Path64& path : piece) {
                        for (std::size_t k = 0; !anchored && k < path.size(); ++k) {
                            const Point64& a = path[k];
                            const Point64& b = path[(k + 1) % path.size()];
                            const Shape stroke = Shape::capsule({static_cast<double>(a.x), static_cast<double>(a.y)}, {static_cast<double>(b.x), static_cast<double>(b.y)}, radius);
                            anchored = distance(stroke, item.shape) <= 1.0;
                        }
                    }
                }
            }
        }
        if (anchored) kept_pieces.push_back(std::move(piece));
    }

    // The copper itself, for the zones poured after this one: the middle lines grown by half the stroke.
    if (index < poured.size()) {
        Paths64 middles;
        for (const Paths64& piece : kept_pieces) middles.insert(middles.end(), piece.begin(), piece.end());
        poured[index] = Clipper2Lib::InflatePaths(middles, radius, Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Polygon, 2.0, kArc);
        // Copper drawn as it is keeps its corners: the strokes only say where it reaches.
        if (zone.solid) poured[index] = Clipper2Lib::Union(free, Clipper2Lib::FillRule::NonZero);
        for (const Path64& path : poured[index]) {
            std::vector<Point>& ring = zone.filled.emplace_back();
            for (const Point64& p : path) ring.push_back({static_cast<Coord>(p.x), static_cast<Coord>(p.y)});
        }
    }
    // Strokes along every outline and hole, then rows across, a little closer than a stroke is wide.
    const double pitch = std::max(1.6 * radius, 10'000.0);
    for (const Paths64& piece : kept_pieces) {
        for (const Path64& path : piece) {
            for (std::size_t k = 0; k < path.size(); ++k) {
                const Point64& a = path[k];
                const Point64& b = path[(k + 1) % path.size()];
                zone.fill.push_back({{static_cast<Coord>(a.x), static_cast<Coord>(a.y)}, {static_cast<Coord>(b.x), static_cast<Coord>(b.y)}});
            }
        }
        const Clipper2Lib::Rect64 box = Clipper2Lib::GetBounds(piece.front());
        for (double y = static_cast<double>(box.top) + pitch / 2; y < static_cast<double>(box.bottom); y += pitch) {
            std::vector<double> crossings;
            for (const Path64& path : piece) {
                for (std::size_t k = 0; k < path.size(); ++k) {
                    const Point64& a = path[k];
                    const Point64& b = path[(k + 1) % path.size()];
                    if ((static_cast<double>(a.y) > y) != (static_cast<double>(b.y) > y)) {
                        crossings.push_back(static_cast<double>(a.x) + static_cast<double>(b.x - a.x) * (y - static_cast<double>(a.y)) / static_cast<double>(b.y - a.y));
                    }
                }
            }
            std::sort(crossings.begin(), crossings.end());
            for (std::size_t c = 0; c + 1 < crossings.size(); c += 2) {
                const Coord from = static_cast<Coord>(std::llround(crossings[c])), to = static_cast<Coord>(std::llround(crossings[c + 1]));
                if (to > from) zone.fill.push_back({{from, static_cast<Coord>(std::llround(y))}, {to, static_cast<Coord>(std::llround(y))}});
            }
        }
    }
}

}  // namespace

void clearZoneFills(Board& board) {
    for (Zone& zone : board.zones) {
        zone.fill.clear();
        zone.filled.clear();
    }
}

void fillZones(Board& board, bool keepLoosePieces, const std::set<int>* layers) {
    for (Zone& zone : board.zones) {
        if (!layers || layers->count(zone.layer)) zone.fill.clear(), zone.filled.clear();
    }
    std::vector<Paths64> poured(board.zones.size());
    // The higher priority first; equal ones in the order of the list.
    std::vector<std::size_t> order(board.zones.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return board.zones[a].priority > board.zones[b].priority; });
    const std::vector<CopperItem> copper = collectCopper(board, false);
    // Zones not poured yet count as nothing for one (their fill is cleared): only those before it in the order. Pours
    // of different layers have nothing to do with each other, so each layer is a piece of work of its own.
    std::map<int, std::vector<std::size_t>> byLayer;
    for (std::size_t i : order) {
        if (!layers || layers->count(board.zones[i].layer)) byLayer[board.zones[i].layer].push_back(i);
    }
    std::vector<const std::vector<std::size_t>*> work;
    for (const auto& [layer, zones] : byLayer) work.push_back(&zones);
    std::atomic<std::size_t> next{0};
    std::exception_ptr failed;
    std::mutex failing;
    const auto pour = [&] {
        for (std::size_t w = next++; w < work.size(); w = next++) {
            try {
                for (std::size_t i : *work[w]) fillZone(board, i, keepLoosePieces, copper, poured);
            } catch (...) {
                const std::lock_guard<std::mutex> lock(failing);
                failed = std::current_exception();
            }
        }
    };
    std::vector<std::thread> helpers;
    const std::size_t hands = std::min<std::size_t>(work.size(), std::max(1u, std::thread::hardware_concurrency()));
    for (std::size_t h = 1; h < hands; ++h) helpers.emplace_back(pour);
    pour();
    for (std::thread& helper : helpers) helper.join();
    if (failed) std::rethrow_exception(failed);
}

namespace {

std::vector<Point> pointsOf(const Path64& path) {
    std::vector<Point> out;
    out.reserve(path.size());
    for (const Point64& p : path) out.push_back({static_cast<Coord>(p.x), static_cast<Coord>(p.y)});
    return out;
}

void collectAreas(const Clipper2Lib::PolyPath64& node, std::vector<ZoneArea>& out) {
    for (const auto& child : node) {
        // child: an outline; its children: holes; theirs: islands again.
        ZoneArea area;
        area.outline = pointsOf(child->Polygon());
        for (const auto& hole : *child) {
            area.holes.push_back(pointsOf(hole->Polygon()));
            collectAreas(*hole, out);
        }
        if (area.outline.size() >= 3) out.push_back(std::move(area));
    }
}

Paths64 areaPaths(const ZoneArea& area) {
    Paths64 paths{pathOf(area.outline)};
    for (const auto& hole : area.holes) paths.push_back(pathOf(hole));
    return paths;
}

// Cuts the copper at the middle of its holes, the middle one first so that each half keeps about half of them,
// until no piece has a hole.
void cutHoles(const Clipper2Lib::PolyTree64& tree, std::vector<std::vector<Point>>& out, int depth) {
    std::vector<ZoneArea> areas;
    collectAreas(tree, areas);
    for (const ZoneArea& area : areas) {
        if (area.holes.empty() || depth > 64) {
            out.push_back(area.outline);
            continue;
        }
        std::vector<int64_t> middles;
        for (const auto& hole : area.holes) {
            const Clipper2Lib::Rect64 box = Clipper2Lib::GetBounds(pathOf(hole));
            middles.push_back(box.left / 2 + box.right / 2);
        }
        std::nth_element(middles.begin(), middles.begin() + static_cast<std::ptrdiff_t>(middles.size() / 2), middles.end());
        const int64_t cut = middles[middles.size() / 2];
        const Paths64 subject = areaPaths(area);
        const Clipper2Lib::Rect64 box = Clipper2Lib::GetBounds(subject);
        for (const Clipper2Lib::Rect64 half : {Clipper2Lib::Rect64(box.left - 1, box.top - 1, cut, box.bottom + 1),
                                              Clipper2Lib::Rect64(cut, box.top - 1, box.right + 1, box.bottom + 1)}) {
            if (half.left >= half.right) continue;
            Clipper2Lib::PolyTree64 piece;
            Clipper2Lib::Clipper64 clip;
            clip.AddSubject(subject);
            clip.AddClip(Paths64{half.AsPath()});
            clip.Execute(Clipper2Lib::ClipType::Intersection, Clipper2Lib::FillRule::EvenOdd, piece);
            cutHoles(piece, out, depth + 1);
        }
    }
}

}  // namespace

std::vector<ZoneArea> zoneAreas(const Zone& zone) {
    std::vector<ZoneArea> out;
    if (zone.filled.empty()) return out;
    Paths64 paths;
    for (const auto& ring : zone.filled) {
        if (ring.size() >= 3) paths.push_back(pathOf(ring));
    }
    Clipper2Lib::PolyTree64 tree;
    Clipper2Lib::Clipper64 union_;
    union_.AddSubject(paths);
    union_.Execute(Clipper2Lib::ClipType::Union, Clipper2Lib::FillRule::EvenOdd, tree);
    collectAreas(tree, out);
    return out;
}

std::vector<std::vector<Point>> zoneSurfaces(const Zone& zone, Coord strip) {
    std::vector<std::vector<Point>> out;
    for (const ZoneArea& area : zoneAreas(zone)) {
        if (area.holes.empty()) {
            out.push_back(area.outline);
        } else {
            Clipper2Lib::PolyTree64 tree;
            Clipper2Lib::Clipper64 union_;
            union_.AddSubject(areaPaths(area));
            union_.Execute(Clipper2Lib::ClipType::Union, Clipper2Lib::FillRule::EvenOdd, tree);
            cutHoles(tree, out, 0);
        }
    }
    if (strip <= 0) return out;
    // A piece without holes cut by a strip gives pieces without holes again.
    std::vector<std::vector<Point>> strips;
    for (const auto& piece : out) {
        const Path64 path = pathOf(piece);
        const Clipper2Lib::Rect64 box = Clipper2Lib::GetBounds(path);
        if (box.right - box.left <= strip) {
            strips.push_back(piece);
            continue;
        }
        for (int64_t x = box.left; x < box.right; x += strip) {
            const Clipper2Lib::Rect64 band(x, box.top - 1, std::min<int64_t>(x + strip, box.right), box.bottom + 1);
            for (const Path64& part : Clipper2Lib::Intersect(Paths64{path}, Paths64{band.AsPath()}, Clipper2Lib::FillRule::EvenOdd)) {
                if (part.size() >= 3) strips.push_back(pointsOf(part));
            }
        }
    }
    return strips;
}

PadJoin padJoinOf(const Board& board, std::size_t index, const CopperItem& pad) {
    const Zone& zone = board.zones[index];
    PadJoin join{zone.padConnection, zone.thermalGap, zone.spokeWidth};
    const std::optional<PadConnection> own = board.footprints[static_cast<std::size_t>(pad.index)].pads[static_cast<std::size_t>(pad.padIndex)].pour;
    if (own) join.how = *own;
    if (board.rules.customRules.empty()) return join;
    const CustomRules& custom = customRulesOf(board);
    if (!custom.has("zone_connection") && !custom.has("thermal_relief_gap") && !custom.has("thermal_spoke_width")) return join;
    RuleItem a{RuleItem::Kind::Pad, pad.index, pad.padIndex, pad.net, pad.layer, pad.shape};
    RuleItem b{RuleItem::Kind::Zone, static_cast<int>(index), -1, zone.net, zone.layer, Shape::circle({(pad.shape.min().x + pad.shape.max().x) / 2, (pad.shape.min().y + pad.shape.max().y) / 2}, 0)};
    if (const RuleConstraint* rule = custom.find(board, "zone_connection", a, &b, zone.layer); rule && !rule->items.empty()) {
        const std::string& how = rule->items.front();
        if (own) join.how = *own;   // what the pad says itself goes before the rules
        else if (how == "solid") join.how = Zone::PadConnection::Solid;
        else if (how == "none") join.how = Zone::PadConnection::None;
        else if (how == "thermal_reliefs" || how == "thermal_relief") join.how = Zone::PadConnection::Thermal;
        else if (how == "thermal_reliefs_pth" || how == "pth_thermal_reliefs") join.how = board.footprints[static_cast<std::size_t>(pad.index)].pads[static_cast<std::size_t>(pad.padIndex)].drill > 0 ? Zone::PadConnection::Thermal : Zone::PadConnection::Solid;
    }
    if (const RuleConstraint* rule = custom.find(board, "thermal_relief_gap", a, &b, zone.layer); rule && rule->min) join.gap = toCoord(*rule->min);
    if (const RuleConstraint* rule = custom.find(board, "thermal_spoke_width", a, &b, zone.layer); rule && (rule->opt || rule->min)) join.spoke = toCoord(rule->opt ? *rule->opt : *rule->min);
    return join;
}

bool onPour(const Zone& zone, Point point) {
    bool in = false;
    for (const std::vector<Point>& ring : zone.filled) in ^= insidePolygon(toVec(point), ring);
    return in;
}

std::vector<Neck> narrowPlaces(const Zone& zone, Coord least, const std::vector<Point>& pads) {
    std::vector<Neck> necks;
    if (least <= 0 || zone.filled.empty()) return necks;
    Paths64 all;
    for (const std::vector<Point>& ring : zone.filled) all.push_back(pathOf(ring));
    Clipper2Lib::PolyTree64 whole;
    Clipper2Lib::Clipper64 clipper;
    clipper.AddSubject(all);
    clipper.Execute(Clipper2Lib::ClipType::Union, Clipper2Lib::FillRule::EvenOdd, whole);
    const double radius = static_cast<double>(least) / 2;
    const std::function<void(const Clipper2Lib::PolyPath64&)> walk = [&](const Clipper2Lib::PolyPath64& node) {
        for (std::size_t i = 0; i < node.Count(); ++i) {
            const Clipper2Lib::PolyPath64& piece = *node[i];
            walk(piece);
            if (piece.IsHole()) continue;
            Paths64 rings{piece.Polygon()};
            for (std::size_t h = 0; h < piece.Count(); ++h) rings.push_back(piece[h]->Polygon());
            // Shrunk by half the width asked for, it falls apart where it is narrower; crumbs do not count.
            const Paths64 shrunk = Clipper2Lib::InflatePaths(rings, -(radius - 500), Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Polygon, 2.0, kArc);
            std::vector<Path64> parts;
            for (const Path64& path : shrunk) {
                if (Clipper2Lib::Area(path) <= radius * radius) continue;
                const bool pad = std::any_of(pads.begin(), pads.end(), [&](Point p) { return Clipper2Lib::PointInPolygon(at(toVec(p)), path) == Clipper2Lib::PointInPolygonResult::IsInside; });
                // The copper of the pad itself; the pour around it has the pad in it as well, but is larger.
                if (pad && std::any_of(shrunk.begin(), shrunk.end(), [&](const Path64& other) {
                        return &other != &path && Clipper2Lib::Area(other) < 0 && Clipper2Lib::PointInPolygon(path.front(), other) == Clipper2Lib::PointInPolygonResult::IsInside; })) continue;
                parts.push_back(path);
            }
            // From one part to the nearest other: the narrow place lies between the two.
            std::vector<bool> joined(parts.size(), false);
            if (!parts.empty()) joined[0] = true;
            for (std::size_t step = 1; step < parts.size(); ++step) {
                double best = 1e300;
                Vec2 from{}, to{};
                std::size_t next = 0;
                for (std::size_t a = 0; a < parts.size(); ++a) {
                    if (!joined[a]) continue;
                    for (std::size_t b = 0; b < parts.size(); ++b) {
                        if (joined[b]) continue;
                        for (const Point64& p : parts[a]) {
                            for (const Point64& q : parts[b]) {
                                const double d = std::hypot(static_cast<double>(p.x - q.x), static_cast<double>(p.y - q.y));
                                if (d < best) best = d, next = b, from = {static_cast<double>(p.x), static_cast<double>(p.y)}, to = {static_cast<double>(q.x), static_cast<double>(q.y)};
                            }
                        }
                    }
                }
                joined[next] = true;
                const Vec2 middle{(from.x + to.x) / 2, (from.y + to.y) / 2};
                // How wide the copper is there: twice the way to the nearest edge.
                double edge = 1e300;
                for (const Path64& ring : rings) {
                    for (std::size_t e = 0; e < ring.size(); ++e) {
                        const Point64 &p = ring[e], &q = ring[(e + 1) % ring.size()];
                        edge = std::min(edge, pointSegmentDistance(middle, {static_cast<double>(p.x), static_cast<double>(p.y)}, {static_cast<double>(q.x), static_cast<double>(q.y)}));
                    }
                }
                necks.push_back({{toCoord(middle.x), toCoord(middle.y)}, std::min(2 * edge, static_cast<double>(least))});
            }
        }
    };
    walk(whole);
    return necks;
}

std::vector<BarePlace> withoutCopper(const Board& board, const std::vector<int>& nets, int reference, const std::string& net) {
    Paths64 there;
    for (const Zone& zone : board.zones) {
        if (zone.layer != reference || (!net.empty() && !matchesPattern(board.nets[static_cast<std::size_t>(zone.net)].name, net))) continue;
        for (const ZoneArea& area : zoneAreas(zone)) {
            const Paths64 one = areaPaths(area);
            there.insert(there.end(), one.begin(), one.end());
        }
    }
    there = Clipper2Lib::Union(there, Clipper2Lib::FillRule::NonZero);
    Paths64 bare;
    std::vector<std::pair<Path64, int>> each;   // with the layer, to say it again
    for (const Track& track : board.tracks) {
        if (track.teardrop || std::find(nets.begin(), nets.end(), track.net) == nets.end()) continue;
        Path64 line;
        for (Point p : trackPoints(track)) line.push_back({p.x, p.y});
        const Paths64 body = Clipper2Lib::InflatePaths({line}, static_cast<double>(track.width) / 2, Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Round, 2.0, kArc);
        for (const Path64& left : Clipper2Lib::Difference(body, there, Clipper2Lib::FillRule::NonZero)) {
            if (std::abs(Clipper2Lib::Area(left)) < 1e8) continue;   // less than 0.01 x 0.01 mm: rounding
            bare.push_back(left), each.emplace_back(left, track.layer);
        }
    }
    std::vector<BarePlace> places;
    for (const Path64& piece : Clipper2Lib::Union(Clipper2Lib::InflatePaths(bare, 1, Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Polygon), Clipper2Lib::FillRule::NonZero)) {
        if (Clipper2Lib::Area(piece) <= 0) continue;
        const Clipper2Lib::Rect64 box = Clipper2Lib::GetBounds(piece);
        BarePlace place{{(box.left + box.right) / 2, (box.top + box.bottom) / 2}, 0};
        for (const auto& [path, layer] : each) {
            if (Clipper2Lib::PointInPolygon(path[0], piece) == Clipper2Lib::PointInPolygonResult::IsOutside) continue;
            place.layer = layer;
            break;
        }
        places.push_back(place);
    }
    return places;
}

std::vector<Sliver> copperSlivers(const Board& board, const std::vector<CopperItem>& items, int layer, double degrees, Coord least) {
    Paths64 copper;
    const auto ring = [&](Path64 path) {
        if (path.size() < 3) return;
        if (Clipper2Lib::Area(path) < 0) std::reverse(path.begin(), path.end());
        copper.push_back(std::move(path));
    };
    for (const CopperItem& item : items) {
        if (item.kind == CopperItem::Kind::Zone || !item.onLayer(layer)) continue;
        if (item.kind == CopperItem::Kind::Track && board.tracks[static_cast<std::size_t>(item.index)].teardrop) continue;   // fine strands, not one shape
        const Shape& shape = item.shape;
        if (shape.kind == Shape::Kind::Polygon) {
            Path64 path;
            for (Vec2 p : shape.points) path.push_back(at(p));
            ring(std::move(path));
            continue;
        }
        const bool box = shape.kind == Shape::Kind::Rect;
        const double r = shape.r, half = 3.14159265358979323846;
        const int steps = r > 0 ? std::clamp(static_cast<int>(std::ceil(half / 2 / std::acos(std::max(0.0, 1 - kArc / std::max(r, 2 * kArc))) / 2)), 2, 32) : 0;
        Path64 path;
        const auto arc = [&](Vec2 middle, double from, double turn) {
            const int n = std::max(1, static_cast<int>(std::lround(steps * turn / (half / 2))));
            for (int k = 0; k <= (r > 0 ? n : 0); ++k) path.push_back(at({middle.x + r * std::cos(from + turn * k / n), middle.y + r * std::sin(from + turn * k / n)}));
        };
        if (box) {
            arc({shape.b.x - r, shape.b.y - r}, 0, half / 2), arc({shape.a.x + r, shape.b.y - r}, half / 2, half / 2);
            arc({shape.a.x + r, shape.a.y + r}, half, half / 2), arc({shape.b.x - r, shape.a.y + r}, 1.5 * half, half / 2);
        } else {
            const double along = std::atan2(shape.b.y - shape.a.y, shape.b.x - shape.a.x);
            arc(shape.b, along - half / 2, half), arc(shape.a, along + half / 2, half);
        }
        ring(std::move(path));
    }
    for (const Zone& zone : board.zones) {
        if (zone.layer != layer) continue;
        for (const ZoneArea& area : zoneAreas(zone)) {
            ring(pathOf(area.outline));
            for (const auto& hole : area.holes) {
                Path64 path = pathOf(hole);
                if (Clipper2Lib::Area(path) > 0) std::reverse(path.begin(), path.end());
                copper.push_back(std::move(path));
            }
        }
    }
    std::vector<Sliver> found;
    const double sharp = std::cos(degrees * 3.14159265358979323846 / 180);
    constexpr double kNear = 800;   // corners closer than this say nothing of a direction
    for (const Path64& path : Clipper2Lib::Union(copper, Clipper2Lib::FillRule::NonZero)) {
        const std::size_t n = path.size();
        if (n <= 5 || Clipper2Lib::Area(path) <= 0) continue;   // not the holes
        for (std::size_t i = 0; i < n; ++i) {
            const Point64 tip = path[i];
            const auto off = [&](std::size_t k) { return Vec2{static_cast<double>(path[k].x - tip.x), static_cast<double>(path[k].y - tip.y)}; };
            std::size_t before = (i + n - 1) % n, after = (i + 1) % n;
            if (std::hypot(off(before).x, off(before).y) < kNear) continue;   // the corner beside it was looked at
            while (after != before && std::hypot(off(after).x, off(after).y) < kNear) after = (after + 1) % n;
            if (after == before) break;
            const Vec2 a = off(before), b = off(after);
            const double la = std::hypot(a.x, a.y), lb = std::hypot(b.x, b.y), dot = (a.x * b.x + a.y * b.y) / (la * lb);
            // Turning left at an outline that runs counter-clockwise: the copper is in the corner, not round it.
            if (dot <= sharp || b.x * a.y - b.y * a.x <= 0 || std::hypot(a.x - b.x, a.y - b.y) <= static_cast<double>(least)) continue;
            found.push_back({{tip.x, tip.y}, std::acos(std::min(1.0, dot)) * 180 / 3.14159265358979323846});
        }
    }
    return found;
}

}  // namespace ctrleda::core
