#include "ctrleda/core/Stitch.h"

#include "ctrleda/core/Copper.h"
#include "ctrleda/core/Zones.h"

#include <algorithm>
#include <cmath>
#include <random>
#include <set>

namespace ctrleda::core {

namespace {

constexpr double kPi = 3.14159265358979323846;

// Whether a via may stand at a place.
class Ground {
public:
    Ground(const Board& board, int net, Coord diameter, Coord drill) : m_board(board), m_net(net), m_radius(static_cast<double>(diameter) / 2), m_drill(static_cast<double>(drill) / 2) {
        for (CopperItem& item : collectCopper(board, false)) m_items.push_back(std::move(item));
        std::sort(m_items.begin(), m_items.end(), [](const CopperItem& a, const CopperItem& b) { return a.shape.min().x < b.shape.min().x; });
        for (const CopperItem& item : m_items) m_widest = std::max(m_widest, item.shape.max().x - item.shape.min().x);
        m_reach = static_cast<double>(std::max({board.widestClearance(), board.rules.holeToHole, board.rules.holeClearance})) + m_radius;
        for (const Footprint& footprint : board.footprints) {
            for (const Pad& pad : footprint.pads) {
                if (pad.drill <= 0) continue;
                const PadHole hole = padHole(footprint, pad);
                m_holes.push_back({Shape::capsule(toVec(hole.a), toVec(hole.b), static_cast<double>(hole.width) / 2), pad.type == PadType::Mechanical});
            }
        }
        for (const Via& via : board.vias) m_vias.push_back({via.position, static_cast<double>(via.drill) / 2});
        for (std::size_t z = 0; z < board.zones.size(); ++z) {
            if (board.zones[z].net == net && !board.zones[z].filled.empty() && !board.zones[z].thieving) m_pours.push_back(&board.zones[z]);
        }
    }

    bool free(Point p) const {
        const Vec2 c = toVec(p);
        const Shape via = Shape::circle(c, m_radius);
        // On the pours of two layers, wholly.
        std::set<int> layers;
        for (const Zone* zone : m_pours) {
            if (layers.count(zone->layer) || !onPour(*zone, p)) continue;
            bool whole = true;
            for (int k = 0; k < 12 && whole; ++k) {
                whole = onPour(*zone, {toCoord(c.x + m_radius * std::cos(kPi * k / 6)), toCoord(c.y + m_radius * std::sin(kPi * k / 6))});
            }
            if (whole) layers.insert(zone->layer);
        }
        if (layers.size() < 2) return false;
        for (const std::vector<Point>* ring : rings()) {
            const double edge = static_cast<double>(m_board.rules.edgeClearance);
            for (std::size_t e = 0; e < ring->size(); ++e) {
                if (pointSegmentDistance(c, toVec((*ring)[e]), toVec((*ring)[(e + 1) % ring->size()])) < m_radius + edge) return false;
            }
        }
        if (m_board.outline.size() >= 3 && !insidePolygon(c, m_board.outline)) return false;
        for (const std::vector<Point>& cutout : m_board.cutouts) if (insidePolygon(c, cutout)) return false;
        for (const Keepout& keepout : m_board.keepouts) {
            if (!keepout.keepsVias() || keepout.outline.size() < 3) continue;
            if (insidePolygon(c, keepout.outline)) return false;
            for (std::size_t e = 0; e < keepout.outline.size(); ++e) {
                if (pointSegmentDistance(c, toVec(keepout.outline[e]), toVec(keepout.outline[(e + 1) % keepout.outline.size()])) < m_radius) return false;
            }
        }
        for (const auto& [hole, bare] : m_holes) {
            const double gap = distance(c, hole);
            if (gap < m_drill + static_cast<double>(m_board.rules.holeToHole) || (bare && gap < m_radius + static_cast<double>(m_board.rules.holeClearance))) return false;
        }
        for (const auto& [at, drill] : m_vias) {
            if (std::hypot(static_cast<double>(at.x - p.x), static_cast<double>(at.y - p.y)) < drill + m_drill + static_cast<double>(m_board.rules.holeToHole)) return false;
        }
        const auto first = std::lower_bound(m_items.begin(), m_items.end(), c.x - m_reach - m_widest, [](const CopperItem& item, double x) { return item.shape.min().x < x; });
        for (auto item = first; item != m_items.end() && item->shape.min().x <= c.x + m_reach; ++item) {
            if (item->shape.max().x < c.x - m_reach || item->shape.min().y > c.y + m_reach || item->shape.max().y < c.y - m_reach) continue;
            const double gap = distance(via, item->shape);
            if (item->net == m_net && m_net > 0) {
                // Out of the pads: solder runs into a hole there. A track of the net may pass under it.
                if (item->kind == CopperItem::Kind::Pad && gap < static_cast<double>(m_board.rules.clearance) / 2) return false;
                continue;
            }
            if (gap < static_cast<double>(m_board.clearanceAround(m_net, item->net, item->shape, item->layer))) return false;
        }
        return true;
    }
    void add(Point p) { m_vias.push_back({p, m_drill}); }

private:
    const Board& m_board;
    int m_net;
    double m_radius, m_drill, m_widest = 0, m_reach = 0;
    std::vector<CopperItem> m_items;
    std::vector<std::pair<Shape, bool>> m_holes;
    std::vector<std::pair<Point, double>> m_vias;
    std::vector<const Zone*> m_pours;
    std::vector<const std::vector<Point>*> rings() const {
        std::vector<const std::vector<Point>*> all;
        if (m_board.outline.size() >= 3) all.push_back(&m_board.outline);
        for (const std::vector<Point>& cutout : m_board.cutouts) if (cutout.size() >= 3) all.push_back(&cutout);
        return all;
    }
};

}  // namespace

int removeStitching(Board& board, const std::string& name) {
    const std::size_t before = board.vias.size();
    std::erase_if(board.vias, [&](const Via& via) { return !via.stitching.empty() && !via.locked && (name.empty() || via.stitching == name); });
    return static_cast<int>(before - board.vias.size());
}

int stitch(Board& board, const Board::Stitching& how) {
    removeStitching(board, how.name);
    const int net = board.findNet(how.net);
    if (net <= 0 || how.pitch <= 0 || how.name.empty()) return 0;
    const Coord diameter = how.diameter > 0 ? how.diameter : board.viaDiameterOf(net), drill = how.drill > 0 ? how.drill : board.viaDrillOf(net);
    Ground ground(board, net, diameter, drill);
    std::vector<Via> made;
    const auto lay = [&](Point p) {
        if ((how.area.size() >= 3 && !insidePolygon(toVec(p), how.area)) || !ground.free(p)) return false;
        Via via;
        via.net = net;
        via.position = p;
        via.diameter = diameter;
        via.drill = drill;
        via.stitching = how.name;
        made.push_back(via);
        ground.add(p);
        return true;
    };
    if (!how.guarded.empty()) {
        // Rows on both sides of the tracks: a via every `pitch` along them, moved a little along when one place is taken.
        const double pitch = static_cast<double>(how.pitch);
        for (const Track& track : board.tracks) {
            if (track.net == net || track.net <= 0 || track.teardrop) continue;
            const std::string& name = board.nets[static_cast<std::size_t>(track.net)].name;
            if (std::none_of(how.guarded.begin(), how.guarded.end(), [&](const std::string& pattern) { return matchesPattern(name, pattern); })) continue;
            const double off = static_cast<double>(track.width) / 2 + static_cast<double>(how.gap > 0 ? how.gap : board.clearanceBetween(net, track.net)) + static_cast<double>(diameter) / 2 + 1000;
            const std::vector<Point> way = trackPoints(track);
            for (const double side : {1.0, -1.0}) {
                double next = pitch / 2, gone = 0;
                for (std::size_t i = 1; i < way.size(); ++i) {
                    const Vec2 a = toVec(way[i - 1]), b = toVec(way[i]);
                    const double length = std::hypot(b.x - a.x, b.y - a.y);
                    if (length <= 0) continue;
                    const double ux = (b.x - a.x) / length, uy = (b.y - a.y) / length;
                    while (next <= gone + length) {
                        bool laid = false;
                        for (const double shift : {0.0, 0.15, -0.15, 0.3, -0.3}) {
                            const double t = std::clamp(next - gone + shift * pitch, 0.0, length);
                            const Point p{toCoord(a.x + ux * t - uy * off * side), toCoord(a.y + uy * t + ux * off * side)};
                            // Not nearer than half the pitch to one of the row before (at corners the two rows meet).
                            if (std::any_of(made.begin(), made.end(), [&](const Via& via) { return std::hypot(static_cast<double>(via.position.x - p.x), static_cast<double>(via.position.y - p.y)) < pitch * 0.5; })) continue;
                            if ((laid = lay(p))) break;
                        }
                        (void)laid;
                        next += pitch;
                    }
                    gone += length;
                }
            }
        }
    } else {
        std::vector<Point> ring = how.area.size() >= 3 ? how.area : board.outline;
        if (ring.size() < 3) return 0;
        Coord minX = ring[0].x, maxX = minX, minY = ring[0].y, maxY = minY;
        for (Point p : ring) minX = std::min(minX, p.x), maxX = std::max(maxX, p.x), minY = std::min(minY, p.y), maxY = std::max(maxY, p.y);
        if (how.pattern == Board::Stitching::Pattern::Random) {
            // Places at random, none nearer than the pitch to another: no regular grid that could ring at one frequency.
            std::mt19937 dice(20261228);
            std::uniform_real_distribution<double> x(static_cast<double>(minX), static_cast<double>(maxX)), y(static_cast<double>(minY), static_cast<double>(maxY));
            const double area = static_cast<double>(maxX - minX) * static_cast<double>(maxY - minY), pitch = static_cast<double>(how.pitch);
            const long tries = static_cast<long>(std::min(200000.0, 30 * area / (pitch * pitch) + 100));
            for (long i = 0; i < tries; ++i) {
                const Point p{toCoord(x(dice)), toCoord(y(dice))};
                if (std::any_of(made.begin(), made.end(), [&](const Via& via) { return std::hypot(static_cast<double>(via.position.x - p.x), static_cast<double>(via.position.y - p.y)) < pitch; })) continue;
                lay(p);
            }
        } else {
            const bool staggered = how.pattern == Board::Stitching::Pattern::Staggered;
            int row = 0;
            for (Coord y = minY + how.pitch / 2; y <= maxY; y += how.pitch, ++row) {
                for (Coord x = minX + (staggered && row % 2 ? how.pitch : how.pitch / 2); x <= maxX; x += how.pitch) {
                    // A place taken by something else: near it, up to a third of the pitch away.
                    if (lay({x, y})) continue;
                    bool laid = false;
                    for (const double r : {0.18, 0.33}) {
                        for (int k = 0; k < 8 && !laid; ++k) {
                            laid = lay({x + toCoord(static_cast<double>(how.pitch) * r * std::cos(kPi * k / 4)), y + toCoord(static_cast<double>(how.pitch) * r * std::sin(kPi * k / 4))});
                        }
                        if (laid) break;
                    }
                }
            }
        }
    }
    board.vias.insert(board.vias.end(), made.begin(), made.end());
    return static_cast<int>(made.size());
}

int stitchAll(Board& board) {
    int laid = 0;
    removeStitching(board);
    for (const Board::Stitching& how : board.stitchings) laid += stitch(board, how);
    return laid;
}

}  // namespace ctrleda::core
