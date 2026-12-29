#include "MoreChecks.h"

#include "ctrleda/core/Length.h"
#include "ctrleda/core/Zones.h"
#include "ctrleda/drc/Drc.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <tuple>
#include <map>
#include <queue>
#include <set>

namespace ctrleda::drc {

using namespace core;

namespace {

constexpr double kSlack = 5000.0;  // as for clearances: 0.005 mm

std::string mm(double nm) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%.3f mm", nm / 1e6);
    return buffer;
}

Point middleOf(const Shape& shape) { return {toCoord((shape.min().x + shape.max().x) / 2), toCoord((shape.min().y + shape.max().y) / 2)}; }

std::string byRule(const RuleConstraint& rule) { return " (rule " + rule.rule + ")"; }

// The way along the surface of the board between two pieces of copper: over no cutout. The shortest way touches
// only corners of cutouts, so it is looked for from corner to corner.
class Surface {
public:
    explicit Surface(const Board& board) {
        for (const std::vector<Point>& ring : board.cutouts) {
            if (ring.size() < 3) continue;
            m_rings.push_back(ring);
            for (Point p : ring) m_corners.push_back(toVec(p));
        }
        // A hole without copper is an opening as well: eight corners just around it.
        for (const Footprint& footprint : board.footprints) {
            for (const Pad& pad : footprint.pads) {
                if (pad.type != PadType::Mechanical || pad.drill <= 0) continue;
                const PadHole hole = padHole(footprint, pad);
                std::vector<Point> ring;
                const double r = static_cast<double>(hole.width) / 2, along = std::atan2(static_cast<double>(hole.b.y - hole.a.y), static_cast<double>(hole.b.x - hole.a.x));
                for (int k = 0; k < 24; ++k) {
                    const double angle = along - 1.5707963267948966 + 2 * 3.14159265358979323846 * k / 24;
                    const Point c = k <= 12 ? hole.b : hole.a;
                    ring.push_back({toCoord(static_cast<double>(c.x) + r * std::cos(angle)), toCoord(static_cast<double>(c.y) + r * std::sin(angle))});
                }
                m_rings.push_back(ring);
                for (Point p : ring) m_corners.push_back(toVec(p));
            }
        }
        if (board.outline.size() >= 3) {
            m_edge = board.outline;
            for (Point p : board.outline) m_corners.push_back(toVec(p));
        }
    }
    bool open() const { return m_rings.empty() && m_edge.empty(); }

    // The length of the way, or `most` when it is not shorter than that.
    double way(const Shape& a, const Shape& b, double most) const {
        const auto [from, to] = nearest(a, b);
        if (clear(from, to)) return std::min(most, std::hypot(to.x - from.x, to.y - from.y));
        // Only corners that can lie on a way shorter than `most`.
        std::vector<Vec2> corners;
        std::vector<double> first, last;
        for (Vec2 c : m_corners) {
            const double da = distance(c, a), db = distance(c, b);
            if (da + db >= most) continue;
            corners.push_back(c);
            first.push_back(clear(nearestOf(a, c), c) ? da : 1e300);
            last.push_back(clear(c, nearestOf(b, c)) ? db : 1e300);
        }
        std::vector<double> best = first;
        std::vector<bool> done(corners.size(), false);
        double shortest = most;
        for (;;) {
            std::size_t next = corners.size();
            for (std::size_t i = 0; i < corners.size(); ++i) {
                if (!done[i] && best[i] < shortest && (next == corners.size() || best[i] < best[next])) next = i;
            }
            if (next == corners.size()) return shortest;
            done[next] = true;
            shortest = std::min(shortest, best[next] + last[next]);
            for (std::size_t i = 0; i < corners.size(); ++i) {
                if (done[i]) continue;
                const double step = std::hypot(corners[i].x - corners[next].x, corners[i].y - corners[next].y);
                if (best[next] + step < best[i] && clear(corners[next], corners[i])) best[i] = best[next] + step;
            }
        }
    }

private:
    std::vector<std::vector<Point>> m_rings;
    std::vector<Point> m_edge;
    std::vector<Vec2> m_corners;

    static Vec2 nearestOn(Vec2 a, Vec2 b, Vec2 p) {
        const double dx = b.x - a.x, dy = b.y - a.y, length = dx * dx + dy * dy;
        const double t = length > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / length, 0.0, 1.0) : 0;
        return {a.x + t * dx, a.y + t * dy};
    }
    // The point of a shape nearest to `p`.
    static Vec2 nearestOf(const Shape& shape, Vec2 p) {
        if (shape.kind == Shape::Kind::Capsule) {
            const Vec2 c = nearestOn(shape.a, shape.b, p);
            const double d = std::hypot(p.x - c.x, p.y - c.y);
            return d <= shape.r ? p : Vec2{c.x + (p.x - c.x) * shape.r / d, c.y + (p.y - c.y) * shape.r / d};
        }
        if (shape.kind == Shape::Kind::Rect) return {std::clamp(p.x, shape.min().x, shape.max().x), std::clamp(p.y, shape.min().y, shape.max().y)};
        if (distance(p, shape) <= 0) return p;
        Vec2 found = p;
        double best = 1e300;
        for (std::size_t i = 0; i < shape.points.size(); ++i) {
            const Vec2 c = nearestOn(shape.points[i], shape.points[(i + 1) % shape.points.size()], p);
            const double d = std::hypot(p.x - c.x, p.y - c.y);
            if (d < best) best = d, found = c;
        }
        return found;
    }
    static std::pair<Vec2, Vec2> nearest(const Shape& a, const Shape& b) {
        Vec2 p{(a.min().x + a.max().x) / 2, (a.min().y + a.max().y) / 2}, q{};
        for (int i = 0; i < 40; ++i) {   // from one to the other: comes to the nearest pair for shapes without dents
            q = nearestOf(b, p);
            p = nearestOf(a, q);
        }
        return {p, q};
    }
    // Whether the line runs over the board all the way. Touching a corner or running along an edge is over it.
    bool clear(Vec2 a, Vec2 b) const {
        const double length = std::hypot(b.x - a.x, b.y - a.y);
        if (length < 2) return true;
        const auto crossed = [&](const std::vector<Point>& ring) {
            for (std::size_t e = 0; e < ring.size(); ++e) {
                const Vec2 c = toVec(ring[e]), d = toVec(ring[(e + 1) % ring.size()]);
                const auto side = [](Vec2 p, Vec2 q, Vec2 r) { return (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x); };
                const double edge = std::hypot(d.x - c.x, d.y - c.y);
                if (edge <= 0) continue;
                const double s1 = side(a, b, c) / length, s2 = side(a, b, d) / length, s3 = side(c, d, a) / edge, s4 = side(c, d, b) / edge;
                if (((s1 > 10 && s2 < -10) || (s1 < -10 && s2 > 10)) && ((s3 > 10 && s4 < -10) || (s3 < -10 && s4 > 10))) return true;
            }
            return false;
        };
        const Vec2 middle{(a.x + b.x) / 2, (a.y + b.y) / 2};
        const auto within = [&](const std::vector<Point>& ring) {   // the middle inside, and not on the edge itself
            if (!insidePolygon(middle, ring)) return false;
            for (std::size_t e = 0; e < ring.size(); ++e) {
                if (pointSegmentDistance(middle, toVec(ring[e]), toVec(ring[(e + 1) % ring.size()])) < 10) return false;
            }
            return true;
        };
        for (const std::vector<Point>& ring : m_rings) {
            if (crossed(ring) || within(ring)) return false;
        }
        if (!m_edge.empty()) {
            if (crossed(m_edge)) return false;
            if (!insidePolygon(middle, m_edge)) {
                double nearestEdge = 1e300;
                for (std::size_t e = 0; e < m_edge.size(); ++e) nearestEdge = std::min(nearestEdge, pointSegmentDistance(middle, toVec(m_edge[e]), toVec(m_edge[(e + 1) % m_edge.size()])));
                if (nearestEdge > 10) return false;
            }
        }
        return true;
    }
};

}  // namespace

RuleItem ruleItem(const Board& board, const CopperItem& item) {
    (void)board;
    return core::ruleItem(item);
}

void moreChecks(const Board& board, const std::vector<CopperItem>& items, const CustomRules& custom, const Add& add) {
    const auto asked = [&](const char* type) { return severityOf(board, type) != Severity::Ignore; };

    // A text of rules that cannot be read holds nothing: say so instead of passing the board.
    if (!board.rules.customRules.empty() && custom.empty()) {
        try {
            (void)CustomRules(board.rules.customRules);
        } catch (const std::exception& error) {
            add("rule_text", std::string("the rules with conditions cannot be read: ") + error.what(), {}, -1, 0, 0);
        }
    }

    // ---- pairs of copper ---------------------------------------------------------------------------------------
    // Pairs near each other, found on a grid: each pair once.
    const auto pairs = [&](double reach, const auto& wanted, const auto& look) {
        std::vector<std::size_t> order(items.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return items[a].shape.min().x < items[b].shape.min().x; });
        for (std::size_t k = 0; k < order.size(); ++k) {
            const CopperItem& a = items[order[k]];
            const double end = a.shape.max().x + reach;
            for (std::size_t m = k + 1; m < order.size() && items[order[m]].shape.min().x <= end; ++m) {
                const CopperItem& b = items[order[m]];
                if (b.shape.min().y - reach > a.shape.max().y || a.shape.min().y - reach > b.shape.max().y || !a.sharesLayer(b) || !wanted(a, b)) continue;
                look(a, b);
            }
        }
    };
    const auto place = [](const CopperItem& a, const CopperItem& b) {
        const Point p = middleOf(a.shape), q = middleOf(b.shape);
        return Point{(p.x + q.x) / 2, (p.y + q.y) / 2};
    };
    if (custom.has("creepage")) {
        const Surface surface(board);
        std::map<std::pair<int, int>, std::pair<double, std::string>> worst;   // one finding for a pair of nets on a side
        const double reach = custom.widest("creepage");
        pairs(reach, [](const CopperItem& a, const CopperItem& b) { return a.net != b.net && a.net > 0 && b.net > 0; }, [&](const CopperItem& a, const CopperItem& b) {
            for (int layer : {0, board.copperLayers - 1}) {   // the surfaces of the board
                if (!a.onLayer(layer) || !b.onLayer(layer) || (layer > 0 && a.onLayer(0) && b.onLayer(0))) continue;
                const RuleItem ra = ruleItem(board, a), rb = ruleItem(board, b);
                const RuleConstraint* rule = custom.find(board, "creepage", ra, &rb, layer);
                if (!rule || !rule->min || distance(a.shape, b.shape) >= *rule->min) continue;
                const double way = surface.way(a.shape, b.shape, *rule->min);
                if (way + kSlack >= *rule->min) continue;
                const std::pair<int, int> nets{std::min(a.net, b.net) * 2 + (layer > 0 ? 1 : 0), std::max(a.net, b.net)};
                const auto known = worst.find(nets);
                if (known != worst.end() && known->second.first <= way) continue;
                worst[nets] = {way, {}};
                add("creepage", describe(board, a) + " (" + board.nets[static_cast<std::size_t>(a.net)].name + ") and " + describe(board, b) + " (" +
                    board.nets[static_cast<std::size_t>(b.net)].name + ") are " + mm(way) + " apart along the surface, rule is " + mm(*rule->min) + byRule(*rule),
                    place(a, b), layer, way / 1e6, *rule->min / 1e6);
            }
        });
    }
    if (custom.has("physical_clearance")) {
        std::set<std::tuple<int, int, int, int, int, int>> toldPairs;
        // The ends of one arc that nearly closes into a ring.
        for (std::size_t t = 0; t < board.tracks.size(); ++t) {
            const Track& track = board.tracks[t];
            if (track.bow == 0) continue;
            const double ends = std::hypot(static_cast<double>(track.b.x - track.a.x), static_cast<double>(track.b.y - track.a.y)), gap = ends - static_cast<double>(track.width);
            if (std::abs(static_cast<double>(track.bow)) <= ends / 2 || gap <= 0) continue;   // less than half a ring
            const RuleItem item{RuleItem::Kind::Track, static_cast<int>(t), -1, track.net, track.layer, Shape::circle(toVec(track.a), static_cast<double>(track.width) / 2)};
            const RuleConstraint* rule = custom.find(board, "physical_clearance", item, nullptr, track.layer);
            if (rule && rule->min && gap + kSlack < *rule->min) {
                add("physical_clearance", "the two ends of the arc of track " + std::to_string(t) + " are " + mm(gap) + " apart, rule is " + mm(*rule->min) + byRule(*rule), track.a, track.layer, gap / 1e6, *rule->min / 1e6);
            }
        }
        // A shape drawn in copper with a slit or a notch narrower than that.
        for (std::size_t z = 0; z < board.zones.size(); ++z) {
            const Zone& zone = board.zones[z];
            const std::size_t n = zone.outline.size();
            if (!zone.solid || n < 4) continue;
            const RuleItem item{RuleItem::Kind::Zone, static_cast<int>(z), -1, zone.net, zone.layer, Shape::circle(toVec(zone.outline[0]), 0)};
            const RuleConstraint* rule = custom.find(board, "physical_clearance", item, nullptr, zone.layer);
            if (!rule || !rule->min) continue;
            const auto corner = [&](std::size_t i) { return toVec(zone.outline[i % n]); };
            const auto side = [&](std::size_t i) { return Shape::capsule(corner(i), corner(i + 1), 0); };
            const auto turn = [&](std::size_t i, std::size_t j) {   // how far the two sides point apart, 0 to 180
                const Vec2 a{corner(i + 1).x - corner(i).x, corner(i + 1).y - corner(i).y}, b{corner(j + 1).x - corner(j).x, corner(j + 1).y - corner(j).y};
                return std::abs(std::atan2(a.x * b.y - a.y * b.x, a.x * b.x + a.y * b.y)) * 180 / 3.14159265358979323846;
            };
            std::vector<std::pair<Point, double>> found;
            for (std::size_t i = 0; i < n; ++i) {
                for (std::size_t j = i + 1; j < n; ++j) {
                    // Sides next to each other - round a gentle curve all of them - meet by nature; only one that turns back is a notch.
                    bool curve = true;
                    for (std::size_t k = i + 1; k <= j && curve; ++k) curve = turn(i, k) < 160;
                    bool other = true;
                    for (std::size_t k = j + 1; k <= i + n && other; ++k) other = turn(j, k % n) < 160;
                    if (curve || other) continue;
                    const double gap = distance(side(i), side(j));
                    if (gap + kSlack >= *rule->min) continue;
                    const Point at{toCoord((side(i).min().x + side(i).max().x + side(j).min().x + side(j).max().x) / 4), toCoord((side(i).min().y + side(i).max().y + side(j).min().y + side(j).max().y) / 4)};
                    // The narrow place, not the copper between the two sides.
                    const bool touching = j == i + 1 || (i == 0 && j == n - 1);
                    if (!touching && insidePolygon(toVec(at), zone.outline)) continue;
                    if (touching) {   // a sharp corner of the copper itself is no slit: the inside of the angle must be free
                        const Vec2 p = corner(j == i + 1 ? j : 0), a = corner(j == i + 1 ? i : n - 1), b = corner(j == i + 1 ? j + 1 : 1);
                        const Vec2 into{(a.x + b.x) / 2 - p.x, (a.y + b.y) / 2 - p.y};
                        const double long_ = std::hypot(into.x, into.y);
                        if (long_ <= 0 || insidePolygon({p.x + into.x / long_ * 1000, p.y + into.y / long_ * 1000}, zone.outline)) continue;
                    }
                    found.emplace_back(at, gap);
                }
            }
            if (found.empty()) continue;
            const auto worst = std::min_element(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
            add("physical_clearance", "a slit in the shape drawn in copper, zone " + std::to_string(z) + ", is narrower than " + mm(*rule->min) + byRule(*rule), worst->first, zone.layer, worst->second / 1e6, *rule->min / 1e6);
        }
        pairs(custom.widest("physical_clearance"), [&](const CopperItem& a, const CopperItem& b) {
            // Strokes of one pour, and pads of one footprint, are one thing.
            return !(a.kind == b.kind && a.index == b.index);
        }, [&](const CopperItem& a, const CopperItem& b) {
            const RuleItem ra = ruleItem(board, a), rb = ruleItem(board, b);
            const RuleConstraint* rule = custom.find(board, "physical_clearance", ra, &rb, a.layer >= 0 ? a.layer : b.layer);
            if (!rule || !rule->min) return;
            const double gap = distance(a.shape, b.shape);
            if (gap + kSlack >= *rule->min) return;
            const auto piece = [](const CopperItem& item) { return item.kind == CopperItem::Kind::Pad ? item.padIndex : 0; };
            if (!toldPairs.insert({static_cast<int>(a.kind), a.index, piece(a), static_cast<int>(b.kind), b.index, piece(b)}).second) return;
            add("physical_clearance", describe(board, a) + " and " + describe(board, b) + " are " + mm(gap) + " apart, rule is " + mm(*rule->min) + byRule(*rule),
                place(a, b), a.layer >= 0 ? a.layer : b.layer, gap / 1e6, *rule->min / 1e6);
        });
    }

    // ---- holes: copper of other nets (hole_clearance of a rule), and anything at all -------------------------------
    for (const char* type : {"hole_clearance", "physical_hole_clearance"}) {
        if (!custom.has(type)) continue;
        const bool any = type[0] == 'p';
        struct Drilled { Shape shape; RuleItem item; std::string name; int footprint; };
        std::vector<Drilled> holes;
        for (std::size_t f = 0; f < board.footprints.size(); ++f) {
            for (std::size_t p = 0; p < board.footprints[f].pads.size(); ++p) {
                const Pad& pad = board.footprints[f].pads[p];
                if (pad.drill <= 0) continue;
                const PadHole hole = padHole(board.footprints[f], pad);
                RuleItem item = padItem(board, board.footprints[f], pad);
                holes.push_back({Shape::capsule(toVec(hole.a), toVec(hole.b), static_cast<double>(hole.width) / 2), item, "the hole of " + board.footprints[f].reference + "." + pad.name, static_cast<int>(f)});
            }
        }
        for (std::size_t v = 0; v < board.vias.size(); ++v) {
            const Shape shape = Shape::circle(toVec(board.vias[v].position), static_cast<double>(board.vias[v].drill) / 2);
            holes.push_back({shape, {RuleItem::Kind::Via, static_cast<int>(v), -1, board.vias[v].net, -1, shape}, "the hole of via " + std::to_string(v), -1});
        }
        const double reach = custom.widest(type);
        for (const Drilled& hole : holes) {
            for (const CopperItem& item : items) {
                const bool own = (item.kind == CopperItem::Kind::Pad && item.index == hole.footprint) || (item.kind == CopperItem::Kind::Via && hole.footprint < 0 && item.index == hole.item.index);
                if (own || (!any && item.net == hole.item.net && item.net > 0)) continue;
                if (item.shape.min().x - reach > hole.shape.max().x || hole.shape.min().x - reach > item.shape.max().x || item.shape.min().y - reach > hole.shape.max().y ||
                    hole.shape.min().y - reach > item.shape.max().y) continue;
                const RuleItem other = ruleItem(board, item);
                const RuleConstraint* rule = custom.find(board, type, other, &hole.item, item.layer);
                if (!rule || !rule->min) continue;
                const double gap = distance(item.shape, hole.shape);
                if (gap + kSlack >= *rule->min) continue;
                add(any ? "physical_clearance" : "hole_clearance", describe(board, item) + " is " + mm(gap) + " from " + hole.name + ", rule is " + mm(*rule->min) + byRule(*rule), middleOf(hole.shape), item.layer, gap / 1e6, *rule->min / 1e6);
            }
        }
    }

    // ---- what must not be there, and what must be true -------------------------------------------------------------
    if (custom.has("disallow") || custom.has("assertion")) {
        const auto judge = [&](const RuleItem& item, const std::string& name, std::initializer_list<const char*> kinds) {
            for (const RuleConstraint* rule : custom.all(board, "disallow", item)) {
                const bool meant = std::any_of(rule->items.begin(), rule->items.end(), [&](const std::string& word) {
                    return std::any_of(kinds.begin(), kinds.end(), [&](const char* kind) { return word == kind; });
                });
                if (!meant) continue;
                add("disallowed", name + " is not allowed there" + byRule(*rule), middleOf(item.shape), item.layer, 0, 0);
                break;
            }
            for (const RuleConstraint* rule : custom.all(board, "assertion", item)) {
                if (!CustomRules::holds(board, rule->test, item)) add("assertion", name + ": it does not hold that " + rule->test + byRule(*rule), middleOf(item.shape), item.layer, 0, 0);
            }
        };
        std::set<int> poured;
        for (const CopperItem& item : items) {
            const RuleItem asking = ruleItem(board, item);
            const std::string name = describe(board, item);
            switch (item.kind) {
                case CopperItem::Kind::Track: judge(asking, name, {"track"}); break;
                case CopperItem::Kind::Pad: judge(asking, name, {"pad"}); break;
                case CopperItem::Kind::Via: {
                    const Via& via = board.vias[static_cast<std::size_t>(item.index)];
                    if (viaIsThrough(board, via)) judge(asking, name, {"via", "through_via"});
                    else if (viaIsMicro(board, via)) judge(asking, name, {"via", "micro_via"});
                    else judge(asking, name, {"via", "blind_via", "buried_via"});
                    break;
                }
                case CopperItem::Kind::Zone:
                    if (custom.has("disallow") && !poured.count(item.index)) {
                        for (const RuleConstraint* rule : custom.all(board, "disallow", asking)) {
                            if (std::find(rule->items.begin(), rule->items.end(), "zone") == rule->items.end()) continue;
                            poured.insert(item.index);
                            add("disallowed", name + " is not allowed there" + byRule(*rule), middleOf(item.shape), item.layer, 0, 0);
                            break;
                        }
                    }
                    break;
            }
        }
        for (std::size_t f = 0; f < board.footprints.size(); ++f) {
            const Footprint& footprint = board.footprints[f];
            Vec2 low = toVec(footprint.position), high = low;
            for (const Pad& pad : footprint.pads) {
                const Shape shape = padShape(footprint, pad);
                low = {std::min(low.x, shape.min().x), std::min(low.y, shape.min().y)}, high = {std::max(high.x, shape.max().x), std::max(high.y, shape.max().y)};
            }
            judge({RuleItem::Kind::Footprint, static_cast<int>(f), -1, 0, footprint.side == Side::Back ? board.copperLayers - 1 : 0, Shape::rect(low, high)}, footprint.reference, {"footprint"});
            for (const Pad& pad : footprint.pads) {
                if (pad.drill <= 0) continue;
                const PadHole hole = padHole(footprint, pad);
                RuleItem item{RuleItem::Kind::Hole, static_cast<int>(f), -1, pad.net, -1, Shape::capsule(toVec(hole.a), toVec(hole.b), static_cast<double>(hole.width) / 2)};
                judge(item, "the hole of " + footprint.reference + "." + pad.name, {"hole"});
            }
        }
        for (const PlacedGraphic& placed : placedGraphics(board)) {
            if (placed.points.empty()) continue;
            const bool text = placed.graphic->kind == FootprintGraphic::Kind::Text;
            RuleItem item{text ? RuleItem::Kind::Text : RuleItem::Kind::Graphic, placed.footprint, -1, 0, -1, Shape::circle(toVec(placed.points[0]), 0), placed.graphic, placed.text};
            if (!text) {
                Vec2 low = toVec(placed.points[0]), high = low;
                for (Point p : placed.points) low = {std::min(low.x, toVec(p).x), std::min(low.y, toVec(p).y)}, high = {std::max(high.x, toVec(p).x), std::max(high.y, toVec(p).y)};
                item.shape = Shape::rect(low, high);
            }
            judge(item, text ? "the text " + placed.text : std::string("a drawing on ") + drawLayerName(placed.graphic->layer, placed.back), text ? std::initializer_list<const char*>{"text"} : std::initializer_list<const char*>{"graphic"});
        }
    }

    // ---- nets: how many vias, how long, how much apart ---------------------------------------------------------------
    if (custom.has("via_count") || custom.has("length") || custom.has("skew")) {
        std::map<std::string, std::vector<std::pair<int, double>>> together;   // by rule of a skew: the nets and their length
        std::map<std::string, const RuleConstraint*> skews;
        for (int net = 1; net < static_cast<int>(board.nets.size()); ++net) {
            RuleItem item;
            for (std::size_t t = 0; t < board.tracks.size() && item.kind == RuleItem::Kind::None; ++t) {
                const Track& track = board.tracks[t];
                if (track.net == net && !track.teardrop) item = {RuleItem::Kind::Track, static_cast<int>(t), -1, net, track.layer, Shape::capsule(toVec(track.a), toVec(track.b), static_cast<double>(track.width) / 2)};
            }
            if (item.kind == RuleItem::Kind::None) continue;
            const Point at = middleOf(item.shape);
            const std::string& name = board.nets[static_cast<std::size_t>(net)].name;
            if (const RuleConstraint* rule = custom.find(board, "via_count", item); rule && rule->max) {
                const auto count = std::count_if(board.vias.begin(), board.vias.end(), [&](const Via& via) { return via.net == net; });
                if (static_cast<double>(count) > *rule->max + 0.5) {
                    add("via_count", "net " + name + " has " + std::to_string(count) + " vias, the most is " + std::to_string(static_cast<int>(*rule->max)) + byRule(*rule), at, -1, static_cast<double>(count), *rule->max);
                }
            }
            const RuleConstraint* length = custom.find(board, "length", item);
            const RuleConstraint* skew = custom.find(board, "skew", item);
            if (!length && !skew) continue;
            const double nm = netLength(board, net);
            const auto said = [](double value, bool time) {
                if (!time) return mm(value);
                char buffer[32];
                std::snprintf(buffer, sizeof buffer, "%.1f ps", value);
                return std::string(buffer);
            };
            if (length) {
                const double is = length->time ? netDelay(board, net) : nm;
                if (length->min && is + 1 < *length->min) add("length", "net " + name + " is " + said(is, length->time) + " long, at least " + said(*length->min, length->time) + " is asked for" + byRule(*length), at, -1, is / 1e6, *length->min / 1e6);
                if (length->max && is - 1 > *length->max) add("length", "net " + name + " is " + said(is, length->time) + " long, " + said(*length->max, length->time) + " at most is asked for" + byRule(*length), at, -1, is / 1e6, *length->max / 1e6);
            }
            if (skew && skew->max) {
                const bool inPairs = std::find(skew->items.begin(), skew->items.end(), "within_diff_pairs") != skew->items.end();
                std::string group = skew->rule;
                if (inPairs) {
                    bool paired = false;
                    for (const DiffPair& pair : findDiffPairs(board)) {
                        if (pair.positive == net || pair.negative == net) group += "\n" + pair.name, paired = true;
                    }
                    if (!paired) continue;
                }
                together[group].push_back({net, skew->time ? netDelay(board, net) : nm});
                skews[group] = skew;
            }
        }
        for (const auto& [group, nets] : together) {
            const RuleConstraint& rule = *skews[group];
            const auto longest = std::max_element(nets.begin(), nets.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
            for (const auto& [net, length] : nets) {
                const double off = longest->second - length;
                if (off <= *rule.max + (rule.time ? 0.05 : kSlack)) continue;
                Point at{};
                for (const Track& track : board.tracks) if (track.net == net) at = trackMiddle(track);
                char buffer[96];
                if (rule.time) std::snprintf(buffer, sizeof buffer, "%.1f ps shorter than ", off);
                add("skew", "net " + board.nets[static_cast<std::size_t>(net)].name + " is " + (rule.time ? std::string(buffer) : mm(off) + " shorter than ") + board.nets[static_cast<std::size_t>(longest->first)].name + byRule(rule), at, -1, off / 1e6, *rule.max / 1e6);
            }
        }
    }

    // ---- chains of nets: how long from end to end, what branches off, and the copper under them ----------------------
    if (custom.has("net_chain_length") || custom.has("stub_length") || custom.has("return_path")) {
        for (const NetChain& chain : board.rules.netChains) {
            const std::vector<int> nets = chainNets(board, chain);
            const RuleConstraint *length = nullptr, *branch = nullptr, *under = nullptr;
            Point at{};
            for (std::size_t t = 0; t < board.tracks.size(); ++t) {
                const Track& track = board.tracks[t];
                if (track.teardrop || std::find(nets.begin(), nets.end(), track.net) == nets.end()) continue;
                const RuleItem item{RuleItem::Kind::Track, static_cast<int>(t), -1, track.net, track.layer, Shape::capsule(toVec(track.a), toVec(track.b), static_cast<double>(track.width) / 2)};
                if (at == Point{}) at = trackMiddle(track);
                if (!length) length = custom.find(board, "net_chain_length", item);
                if (!branch) branch = custom.find(board, "stub_length", item);
                if (!under) under = custom.find(board, "return_path", item);
                if ((length || !custom.has("net_chain_length")) && (branch || !custom.has("stub_length")) && (under || !custom.has("return_path"))) break;
            }
            const auto said = [](double value, bool time) {
                if (!time) return mm(value);
                char buffer[32];
                std::snprintf(buffer, sizeof buffer, "%.1f ps", value);
                return std::string(buffer);
            };
            if (length || branch) {
                const ChainPath path = chainPath(board, chain);
                if (length) {
                    const double is = length->time ? path.delay : path.length, room = length->time ? 0.05 : 1;
                    if (length->min && is + room < *length->min) add("chain_length", "the chain " + chain.name + " is " + said(is, length->time) + " long, at least " + said(*length->min, length->time) + " is asked for" + byRule(*length), at, -1, is / 1e6, *length->min / 1e6);
                    if (length->max && is - room > *length->max) add("chain_length", "the chain " + chain.name + " is " + said(is, length->time) + " long, " + said(*length->max, length->time) + " at most is asked for" + byRule(*length), at, -1, is / 1e6, *length->max / 1e6);
                }
                if (branch) {
                    const double room = branch->time ? 0.05 : 1;
                    const auto judge = [&](double is, Point where, int layer) {
                        if ((!branch->max || is - room <= *branch->max) && (!branch->min || is + room >= *branch->min)) return;
                        const double asked = branch->max && is > *branch->max ? *branch->max : *branch->min;
                        add("chain_stub", "a branch of the chain " + chain.name + " is " + said(is, branch->time) + " long, " + said(asked, branch->time) + " is asked for" + byRule(*branch), where, layer, is / 1e6, asked / 1e6);
                    };
                    if (path.status == ChainPath::Status::Through) {
                        for (const ChainPath::Stub& stub : path.stubs) judge(branch->time ? stub.delay : stub.length, stub.at, stub.layer);
                    } else {
                        // No way from end to end: each net that has no end on it counts as a branch.
                        for (int net : nets) {
                            const auto ends = [&](const std::string& end) {
                                const std::size_t dot = end.rfind('.');
                                const int part = dot == std::string::npos ? -1 : board.findFootprint(end.substr(0, dot));
                                if (part < 0) return false;
                                const std::vector<Pad>& pads = board.footprints[static_cast<std::size_t>(part)].pads;
                                return std::any_of(pads.begin(), pads.end(), [&](const Pad& pad) { return pad.net == net && pad.name == end.substr(dot + 1); });
                            };
                            if (ends(chain.from) || ends(chain.to)) continue;
                            for (const Track& track : board.tracks) {
                                if (track.net != net || track.teardrop) continue;
                                judge(branch->time ? netDelay(board, net) : netLength(board, net), trackMiddle(track), track.layer);
                                break;
                            }
                        }
                    }
                }
            }
            if (under) {
                std::string layer, net;
                for (const std::string& item : under->items) (item.rfind("layer=", 0) == 0 ? layer : net) = item.substr(item.find('=') + 1);
                const int reference = board.findLayer(layer);
                if (reference < 0) continue;
                for (const BarePlace& place : withoutCopper(board, nets, reference, net)) {
                    add("chain_return_path", "the chain " + chain.name + " has no copper" + (net.empty() ? "" : " of " + net) + " on " + layer + " here" + byRule(*under), place.at, place.layer, 0, 0);
                }
            }
        }
    }
    if (asked("chain_profiles")) {
        for (const NetChain& chain : board.rules.netChains) {
            std::set<std::string> profiles;
            for (int net : chainNets(board, chain)) {
                const NetClass* netClass = board.classOf(net);
                profiles.insert(netClass ? netClass->tuningProfile : std::string());
            }
            if (profiles.size() > 1) add("chain_profiles", "the nets of the chain " + chain.name + " have different tuning profiles", {}, -1, 0, 0);
        }
    }
    if (asked("tuning_profile_missing")) {
        for (const NetClass& netClass : board.rules.classes) {
            if (netClass.tuningProfile.empty() || std::any_of(board.rules.tuningProfiles.begin(), board.rules.tuningProfiles.end(), [&](const TuningProfile& one) { return one.name == netClass.tuningProfile; })) continue;
            add("tuning_profile_missing", "the net class " + netClass.name + " names the tuning profile " + netClass.tuningProfile + ", which the board does not have", {}, -1, 0, 0);
        }
    }
    if (asked("tuning_profile_width") && !board.rules.tuningProfiles.empty()) {
        std::set<int> paired;
        for (const DiffPair& pair : findDiffPairs(board)) paired.insert(pair.positive), paired.insert(pair.negative);
        for (std::size_t t = 0; t < board.tracks.size(); ++t) {
            const Track& track = board.tracks[t];
            if (track.teardrop) continue;
            const TuningProfile* profile = board.tuningProfileOf(track.net);
            const TuningProfile::Layer* there = profile && (!profile->pair || paired.count(track.net)) ? profile->on(track.layer) : nullptr;
            if (!there || there->width <= 0 || track.width == there->width) continue;
            add("tuning_profile_width", "track " + std::to_string(t) + " is " + mm(static_cast<double>(track.width)) + " wide, the tuning profile " + profile->name + " says " + mm(static_cast<double>(there->width)), trackMiddle(track), track.layer, toMm(track.width), toMm(there->width));
        }
    }

    // ---- tracks: the corners and the pieces ---------------------------------------------------------------------------
    if (custom.has("track_segment_length")) {
        for (std::size_t t = 0; t < board.tracks.size(); ++t) {
            const Track& track = board.tracks[t];
            if (track.teardrop || track.net == 0) continue;
            const RuleItem item{RuleItem::Kind::Track, static_cast<int>(t), -1, track.net, track.layer, Shape::capsule(toVec(track.a), toVec(track.b), static_cast<double>(track.width) / 2)};
            const RuleConstraint* rule = custom.find(board, "track_segment_length", item);
            if (!rule) continue;
            const double length = trackLength(track);
            if ((rule->min && length + 1 < *rule->min) || (rule->max && length - 1 > *rule->max)) {
                add("track_segment", "track " + std::to_string(t) + " is " + mm(length) + " long" + byRule(*rule), trackMiddle(track), track.layer, length / 1e6, (rule->min && length < *rule->min ? *rule->min : *rule->max) / 1e6);
            }
        }
    }
    if (custom.has("track_angle")) {
        std::map<std::tuple<Coord, Coord, int, int>, std::vector<std::size_t>> ends;
        for (std::size_t t = 0; t < board.tracks.size(); ++t) {
            const Track& track = board.tracks[t];
            if (track.teardrop || track.net == 0 || track.bow != 0) continue;
            ends[{track.a.x, track.a.y, track.layer, track.net}].push_back(t);
            ends[{track.b.x, track.b.y, track.layer, track.net}].push_back(t);
        }
        for (const auto& [at, tracks] : ends) {
            for (std::size_t i = 0; i < tracks.size(); ++i) {
                for (std::size_t j = i + 1; j < tracks.size(); ++j) {
                    const Track &a = board.tracks[tracks[i]], &b = board.tracks[tracks[j]];
                    const Point corner{std::get<0>(at), std::get<1>(at)};
                    const auto away = [&](const Track& track) {
                        const Point far = track.a == corner ? track.b : track.a;
                        return std::atan2(static_cast<double>(far.y - corner.y), static_cast<double>(far.x - corner.x));
                    };
                    double angle = std::abs(away(a) - away(b)) * 180 / 3.14159265358979323846;
                    if (angle > 180) angle = 360 - angle;
                    const RuleItem item{RuleItem::Kind::Track, static_cast<int>(tracks[i]), -1, a.net, a.layer, Shape::circle(toVec(corner), 0)};
                    const RuleConstraint* rule = custom.find(board, "track_angle", item);
                    if (!rule || ((!rule->min || angle + 0.1 >= *rule->min) && (!rule->max || angle - 0.1 <= *rule->max))) continue;
                    char text[64];
                    std::snprintf(text, sizeof text, "%.1f", angle);
                    add("track_angle", std::string("two tracks of ") + board.nets[static_cast<std::size_t>(a.net)].name + " meet at " + text + " degrees" + byRule(*rule), corner, a.layer, angle, rule->min && angle < *rule->min ? *rule->min : rule->max.value_or(0));
                }
            }
        }
    }

    // ---- differential pairs of a rule ----------------------------------------------------------------------------------
    if (custom.has("diff_pair_gap") || custom.has("diff_pair_uncoupled")) {
        for (const DiffPair& pair : findDiffPairs(board)) {
            RuleItem item;
            for (std::size_t t = 0; t < board.tracks.size() && item.kind == RuleItem::Kind::None; ++t) {
                const Track& track = board.tracks[t];
                if (track.net == pair.positive) item = {RuleItem::Kind::Track, static_cast<int>(t), -1, track.net, track.layer, Shape::capsule(toVec(track.a), toVec(track.b), 0)};
            }
            if (item.kind == RuleItem::Kind::None) continue;
            const RuleConstraint* gap = custom.find(board, "diff_pair_gap", item);
            const RuleConstraint* apart = custom.find(board, "diff_pair_uncoupled", item);
            const double own = gap ? gap->opt.value_or(gap->min.value_or(gap->max.value_or(0))) : static_cast<double>(board.rules.diffPairGap);
            const double wanted = own > 0 ? own : static_cast<double>(board.clearanceBetween(pair.positive, pair.negative));
            const DiffPairCoupling coupling = diffPairCoupling(board, pair, toCoord(wanted));
            if (gap && coupling.off > 0) {
                const double low = gap->min.value_or(0), high = gap->max.value_or(1e300);
                if (coupling.worst + kSlack < low || coupling.worst - kSlack > high) {
                    add("diff_pair_gap", "the pair " + pair.name + ": the gap is " + mm(coupling.worst) + " at its furthest off" + byRule(*gap), coupling.at, item.layer, coupling.worst / 1e6, (coupling.worst < low ? low : high) / 1e6);
                }
            }
            const DiffPairUncoupled loose = apart && apart->max ? diffPairUncoupled(board, pair, toCoord(3 * wanted)) : DiffPairUncoupled{};
            if (apart && apart->max && loose.length > *apart->max + kSlack) {
                add("diff_pair_uncoupled", "the pair " + pair.name + " runs apart for " + mm(loose.length) + byRule(*apart), loose.at, item.layer, loose.length / 1e6, *apart->max / 1e6);
            }
        }
    }

    // ---- vias that join nothing ---------------------------------------------------------------------------------------
    if (asked("dangling_via")) {
        for (std::size_t v = 0; v < board.vias.size(); ++v) {
            const Via& via = board.vias[v];
            const Shape shape = Shape::circle(toVec(via.position), static_cast<double>(via.diameter) / 2);
            std::set<int> layers;
            bool through = false;   // a hole of a pad or another via on several layers
            for (const CopperItem& item : items) {
                if (item.net != via.net || (item.kind == CopperItem::Kind::Via && item.index == static_cast<int>(v))) continue;
                if (item.shape.min().x > shape.max().x || shape.min().x > item.shape.max().x || item.shape.min().y > shape.max().y || shape.min().y > item.shape.max().y) continue;
                if (distance(item.shape, shape) > 1) continue;
                if (item.layer >= 0) { if (viaOnLayer(board, via, item.layer)) layers.insert(item.layer); }
                else through = true;
                if (layers.size() > 1 || through) break;
            }
            if (layers.size() > 1 || through) continue;
            const RuleItem item{RuleItem::Kind::Via, static_cast<int>(v), -1, via.net, -1, shape};
            const RuleConstraint* rule = custom.find(board, "via_dangling", item);
            if (rule && (!rule->severity || *rule->severity == Severity::Ignore)) continue;   // it may; with another weight the rule only weighs it
            add("dangling_via", "via " + std::to_string(v) + (via.net > 0 ? " of " + board.nets[static_cast<std::size_t>(via.net)].name : " without a net") + (layers.empty() ? " joins nothing" : " joins copper on one layer only") + (rule ? byRule(*rule) : ""), via.position, -1, 0, 0);
        }
    }

    // ---- pours ----------------------------------------------------------------------------------------------------------
    for (std::size_t z = 0; z < board.zones.size(); ++z) {
        const Zone& zone = board.zones[z];
        if (zone.solid || zone.thieving) continue;
        const std::vector<Point>& ring = zone.outline.empty() ? board.outline : zone.outline;
        const std::string name = "the pour " + (zone.name.empty() ? board.nets[static_cast<std::size_t>(zone.net)].name + " on " + board.layerName(zone.layer) : zone.name);
        const Point start = ring.empty() ? Point{} : ring[0];
        if (zone.net == 0) add("zone_no_net", name + " has no net", start, zone.layer, 0, 0);
        for (std::size_t other = z + 1; other < board.zones.size() && asked("zones_overlap"); ++other) {
            const Zone& next = board.zones[other];
            if (next.solid || next.thieving || next.layer != zone.layer || next.net == zone.net || next.priority != zone.priority || zone.outline.size() < 3 || next.outline.size() < 3) continue;
            bool cross = insidePolygon(toVec(zone.outline[0]), next.outline) || insidePolygon(toVec(next.outline[0]), zone.outline);
            for (std::size_t a = 0; a < zone.outline.size() && !cross; ++a) {
                for (std::size_t b = 0; b < next.outline.size() && !cross; ++b) {
                    cross = segmentDistance(toVec(zone.outline[a]), toVec(zone.outline[(a + 1) % zone.outline.size()]), toVec(next.outline[b]), toVec(next.outline[(b + 1) % next.outline.size()])) <= 0;
                }
            }
            if (cross) add("zones_overlap", name + " overlaps the pour of " + board.nets[static_cast<std::size_t>(next.net)].name + " with the same priority", next.outline[0], zone.layer, 0, 0);
        }
        if (zone.filled.empty()) continue;
        // Spokes: from the middle of the pad through the gap into the pour, four ways.
        if (asked("starved_thermal") && !zone.hatched && (board.rules.minSpokes > 0 || custom.has("min_resolved_spokes"))) {
            for (const CopperItem& item : items) {
                if (item.kind != CopperItem::Kind::Pad || item.net != zone.net || !item.onLayer(zone.layer)) continue;
                const PadJoin join = padJoinOf(board, z, item);
                if (join.how != Zone::PadConnection::Thermal) continue;
                const Vec2 low = item.shape.min(), high = item.shape.max(), middle{(low.x + high.x) / 2, (low.y + high.y) / 2};
                const double off = static_cast<double>(join.gap) + 20'000;
                // A pad outside the pour, or one wholly without copper around it, is not joined to it: a missing connection, not a starved one.
                const Point ends[4] = {{toCoord(high.x + off), toCoord(middle.y)}, {toCoord(low.x - off), toCoord(middle.y)}, {toCoord(middle.x), toCoord(high.y + off)}, {toCoord(middle.x), toCoord(low.y - off)}};
                int spokes = 0;
                for (Point end : ends) spokes += onPour(zone, end) ? 1 : 0;
                if (spokes == 0) continue;
                // A track out of the pad into the pour is as good as a spoke.
                for (const Track& track : board.tracks) {
                    if (track.net != zone.net || track.layer != zone.layer || track.teardrop) continue;
                    const bool a = distance(toVec(track.a), item.shape) <= 0, b = distance(toVec(track.b), item.shape) <= 0;
                    if (a != b && onPour(zone, a ? track.b : track.a)) ++spokes;
                }
                int least = board.rules.minSpokes;
                const RuleItem pad = ruleItem(board, item);
                const RuleConstraint* rule = custom.find(board, "min_resolved_spokes", pad, nullptr, zone.layer);
                if (rule && rule->min) least = static_cast<int>(*rule->min + 0.5);
                if (spokes < least) {
                    add("starved_thermal", describe(board, item) + " is joined to " + name + " by " + std::to_string(spokes) + " spokes, the rules ask for " + std::to_string(least) + (rule ? byRule(*rule) : ""), middleOf(item.shape), zone.layer, spokes, least);
                }
            }
        }
        Coord narrowest = board.rules.minConnection;
        const RuleItem whole{RuleItem::Kind::Zone, static_cast<int>(z), -1, zone.net, zone.layer, Shape::circle(toVec(start), 0)};
        const RuleConstraint* rule = custom.find(board, "connection_width", whole, nullptr, zone.layer);
        if (rule && rule->min) narrowest = toCoord(*rule->min);
        if (narrowest > 0 && asked("connection_width") && !zone.hatched) {
            std::vector<Point> thermal;
            for (const CopperItem& item : items) {
                if (item.kind == CopperItem::Kind::Pad && item.net == zone.net && item.onLayer(zone.layer) && padJoinOf(board, z, item).how == Zone::PadConnection::Thermal) thermal.push_back(middleOf(item.shape));
            }
            for (const Neck& neck : narrowPlaces(zone, narrowest, thermal)) {
                add("connection_width", name + " narrows to " + mm(neck.width) + ", rule is " + mm(static_cast<double>(narrowest)) + (rule ? byRule(*rule) : ""), neck.at, zone.layer, neck.width / 1e6, toMm(narrowest));
            }
        }
    }

    // ---- pads, pieces of pours, micro vias, the ends of tracks in vias ---------------------------------------------
    if (asked("padstack")) {
        for (const Footprint& footprint : board.footprints) {
            for (const Pad& pad : footprint.pads) {
                if (pad.type != PadType::ThroughHole) continue;
                const Coord across = padSlot(pad) ? pad.drillHeight : pad.drill;
                if (pad.drill <= 0) add("padstack", "the pad " + footprint.reference + "." + pad.name + " is for a hole and has none", padPosition(footprint, pad), -1, 0, 0);
                else if (pad.drill >= pad.width && across >= pad.height) add("padstack", "the hole of " + footprint.reference + "." + pad.name + " leaves no copper of the pad", padPosition(footprint, pad), -1, toMm(pad.drill), toMm(pad.width));
            }
        }
    }
    if (asked("isolated_copper") && std::any_of(board.zones.begin(), board.zones.end(), [](const Zone& zone) { return zone.net > 0 && zone.keepIslands && !zone.solid; })) {
        const Connectivity joined = findConnectivity(board);
        std::map<int, int> loose;   // group -> an item of it; -1: something else than a pour is in it
        for (std::size_t i = 0; i < joined.items.size(); ++i) {
            const CopperItem& item = joined.items[i];
            const bool pour = item.kind == CopperItem::Kind::Zone && !board.zones[static_cast<std::size_t>(item.index)].solid;
            const auto [at, fresh] = loose.emplace(joined.group[i], static_cast<int>(i));
            if (!pour) at->second = -1;
        }
        for (const auto& [group, i] : loose) {
            if (i < 0 || joined.items[static_cast<std::size_t>(i)].net <= 0) continue;
            const CopperItem& item = joined.items[static_cast<std::size_t>(i)];
            add("isolated_copper", "a piece of the pour " + board.nets[static_cast<std::size_t>(item.net)].name + " is joined to nothing of its net", middleOf(item.shape), item.layer, 0, 0);
        }
    }
    if (asked("micro_via_core") || asked("micro_via_span")) {
        const std::vector<Board::StackLayer> stack = stackupOf(board);
        for (std::size_t v = 0; v < board.vias.size(); ++v) {
            const Via& via = board.vias[v];
            if (!viaIsMicro(board, via)) continue;
            const int first = viaFirstLayer(board, via), last = viaLastLayer(board, via);
            const std::string name = "the micro via " + std::to_string(v);
            if (last - first > 1) add("micro_via_span", name + " goes through " + std::to_string(last - first) + " dielectrics", via.position, first, last - first, 1);
            int layer = -1;
            bool core = false;
            for (const Board::StackLayer& one : stack) {
                if (one.copper) ++layer;
                else core = core || (layer >= first && layer < last && one.name.find("ore") != std::string::npos);
            }
            if (core && !board.stackup.empty()) add("micro_via_core", name + " goes through a core", via.position, first, 0, 0);
        }
    }
    if (asked("track_off_centre")) {
        for (std::size_t t = 0; t < board.tracks.size(); ++t) {
            const Track& track = board.tracks[t];
            if (track.net <= 0 || track.teardrop) continue;
            for (const Point end : {track.a, track.b}) {
                for (std::size_t v = 0; v < board.vias.size(); ++v) {
                    const Via& via = board.vias[v];
                    if (via.net != track.net || via.position == end || !viaOnLayer(board, via, track.layer)) continue;
                    const double off = std::hypot(static_cast<double>(end.x - via.position.x), static_cast<double>(end.y - via.position.y));
                    if (off > static_cast<double>(via.diameter) / 2) continue;
                    const Point other = end == track.a ? track.b : track.a;
                    // A track that runs over the middle is joined there all the same.
                    if (pointSegmentDistance(toVec(via.position), toVec(end), toVec(other)) < 1000) continue;
                    add("track_off_centre", "track " + std::to_string(t) + " ends in via " + std::to_string(v) + " " + mm(off) + " from its middle", end, track.layer, off / 1e6, 0);
                }
            }
        }
    }

    // ---- holes too deep to be plated, micro vias on each other -----------------------------------------------------
    if (custom.has("hole_aspect_ratio")) {
        const std::vector<Board::StackLayer> stack = stackupOf(board);
        const auto depth = [&](int first, int last) {   // from the outer face of one copper layer to that of the other
            double sum = 0;
            int layer = -1;
            for (const Board::StackLayer& one : stack) {
                if (one.copper) ++layer;
                if (one.copper ? layer >= first && layer <= last : layer >= first && layer < last) sum += static_cast<double>(one.thickness);
            }
            return sum;
        };
        const auto judge = [&](const RuleItem& item, const std::string& name, Point at, double deep, Coord drill) {
            const RuleConstraint* rule = custom.find(board, "hole_aspect_ratio", item);
            if (!rule || !rule->max || *rule->max <= 0 || drill <= 0) return;
            const double ratio = deep / static_cast<double>(drill);
            if (ratio <= *rule->max) return;
            char is[64];
            std::snprintf(is, sizeof is, "%.2f times as deep as wide, the most is %.2f", ratio, *rule->max);
            add("hole_aspect", name + " is " + is + byRule(*rule), at, -1, ratio, *rule->max);
        };
        for (std::size_t v = 0; v < board.vias.size(); ++v) {
            const Via& via = board.vias[v];
            const int first = viaFirstLayer(board, via), last = viaLastLayer(board, via);
            double deep = depth(first, last);
            // A laser stops at the copper it lands on.
            if (viaIsMicro(board, via)) deep -= depth(first == 0 ? last : first, first == 0 ? last : first);
            judge({RuleItem::Kind::Via, static_cast<int>(v), -1, via.net, -1, Shape::circle(toVec(via.position), static_cast<double>(via.drill) / 2)}, "the hole of via " + std::to_string(v), via.position, deep, via.drill);
        }
        for (const Footprint& footprint : board.footprints) {
            for (const Pad& pad : footprint.pads) {
                if (pad.type == PadType::ThroughHole && pad.drill > 0) judge(padItem(board, footprint, pad), "the hole of " + footprint.reference + "." + pad.name, padPosition(footprint, pad), depth(0, board.copperLayers - 1), padDrillWidth(pad));
            }
        }
    }
    if (custom.has("microvia_stack_depth")) {
        std::map<std::pair<Coord, Coord>, std::vector<std::pair<int, std::size_t>>> columns;
        for (std::size_t v = 0; v < board.vias.size(); ++v) {
            if (viaIsMicro(board, board.vias[v])) columns[{board.vias[v].position.x, board.vias[v].position.y}].emplace_back(viaFirstLayer(board, board.vias[v]), v);
        }
        for (auto& [at, column] : columns) {
            std::sort(column.begin(), column.end());
            for (std::size_t from = 0, to = 0; from < column.size(); from = to) {
                for (to = from + 1; to < column.size() && column[to].first == viaLastLayer(board, board.vias[column[to - 1].second]);) ++to;
                const std::size_t v = column[from].second;
                const Via& via = board.vias[v];
                const RuleConstraint* rule = custom.find(board, "microvia_stack_depth", {RuleItem::Kind::Via, static_cast<int>(v), -1, via.net, -1, Shape::circle(toVec(via.position), static_cast<double>(via.diameter) / 2)});
                const int count = static_cast<int>(to - from);
                if (rule && rule->max && count > *rule->max) {
                    add("via_stack", std::to_string(count) + " micro vias stand on each other at via " + std::to_string(v) + ", the most is " + std::to_string(static_cast<int>(*rule->max)) + byRule(*rule), via.position, column[from].first, count, *rule->max);
                }
            }
        }
    }
    // Of the silkscreen the thinnest stroke is a rule of the board; of the other layers only a rule with a condition says one.
    if (asked("line_width") && custom.has("line_width")) {   // drawn in copper: kept as tracks
        for (std::size_t t = 0; t < board.tracks.size(); ++t) {
            const Track& track = board.tracks[t];
            if (!track.drawing) continue;
            const RuleItem item{RuleItem::Kind::Track, static_cast<int>(t), -1, 0, track.layer, Shape::capsule(toVec(track.a), toVec(track.b), static_cast<double>(track.width) / 2)};
            const RuleConstraint* rule = custom.find(board, "line_width", item, nullptr, track.layer);
            const double is = static_cast<double>(track.width);
            if (!rule || !((rule->min && is + 1 < *rule->min) || (rule->max && is - 1 > *rule->max))) continue;
            const double wanted = rule->min && is < *rule->min ? *rule->min : *rule->max;
            add("line_width", "track " + std::to_string(t) + ", drawn in copper, is " + mm(is) + " wide, rule is " + mm(wanted) + byRule(*rule), track.a, track.layer, is / 1e6, wanted / 1e6);
        }
    }
    if (asked("line_width") && (custom.has("line_width") || board.rules.minTextPen > 0)) {
        for (const PlacedGraphic& placed : placedGraphics(board)) {
            const FootprintGraphic& graphic = *placed.graphic;
            if (placed.points.empty() || graphic.kind == FootprintGraphic::Kind::Text || graphic.width <= 0) continue;
            const RuleItem item{RuleItem::Kind::Graphic, placed.footprint, -1, 0, -1, Shape::circle(toVec(placed.points[0]), 0), &graphic};
            const RuleConstraint* rule = custom.find(board, "line_width", item);
            const double is = static_cast<double>(graphic.width);
            const double least = rule ? rule->min.value_or(0) : graphic.layer == DrawLayer::Silkscreen && !graphic.filled ? static_cast<double>(board.rules.minTextPen) : 0, most = rule ? rule->max.value_or(1e300) : 1e300;
            if (is + 1 >= least && is - 1 <= most) continue;
            const double wanted = is < least ? least : most;
            add("line_width", "a line drawn on the layer " + std::string(drawLayerName(graphic.layer, placed.back)) + (placed.footprint >= 0 ? " in " + board.footprints[static_cast<std::size_t>(placed.footprint)].reference : std::string()) +
                " is " + mm(is) + " wide, rule is " + mm(wanted) + (rule ? byRule(*rule) : ""), placed.points[0], placed.back ? board.copperLayers - 1 : 0, is / 1e6, wanted / 1e6);
        }
    }

    if (asked("text_on_edge")) {
        for (const Barcode& code : board.barcodes) {
            if (code.layer == DrawLayer::Edge) add("text_on_edge", "a barcode stands on the layer Edge.Cuts", {}, -1, 0, 0);
        }
    }

    // ---- texts and the silkscreen ----------------------------------------------------------------------------------------
    const bool heights = asked("text_height"), pens = asked("text_thickness"), edges = asked("silk_edge");
    for (const PlacedGraphic& placed : placedGraphics(board)) {
        const FootprintGraphic& graphic = *placed.graphic;
        if (placed.points.empty()) continue;
        const std::string owner = placed.footprint >= 0 ? " of " + board.footprints[static_cast<std::size_t>(placed.footprint)].reference : std::string(" of the board");
        const bool silk = graphic.layer == DrawLayer::Silkscreen;
        if (graphic.kind == FootprintGraphic::Kind::Text && !placed.text.empty()) {
            const Point at = placed.points[0];
            const int layer = placed.back ? board.copperLayers - 1 : 0;
            const RuleItem item{RuleItem::Kind::Text, placed.footprint, -1, 0, -1, Shape::circle(toVec(at), 0), &graphic, placed.text};
            const RuleConstraint* tall = custom.find(board, "text_height", item);
            const RuleConstraint* thick = custom.find(board, "text_thickness", item);
            const double size = static_cast<double>(graphic.size), pen = static_cast<double>(textPenWidth(graphic));
            const double least = tall ? tall->min.value_or(0) : silk ? static_cast<double>(board.rules.minTextHeight) : 0, most = tall ? tall->max.value_or(1e300) : 1e300;
            if (heights && (size + 1 < least || size - 1 > most)) {
                add("text_height", "the text " + placed.text + owner + " is " + mm(size) + " high, rule is " + mm(size < least ? least : most) + (tall ? byRule(*tall) : ""), at, layer, size / 1e6, (size < least ? least : most) / 1e6);
            }
            const double thin = thick ? thick->min.value_or(0) : silk && graphic.font.empty() ? static_cast<double>(board.rules.minTextPen) : 0, fat = thick ? thick->max.value_or(1e300) : 1e300;
            if (pens && (pen + 1 < thin || pen - 1 > fat)) {
                add("text_thickness", "the strokes of the text " + placed.text + owner + " are " + mm(pen) + " wide, rule is " + mm(pen < thin ? thin : fat) + (thick ? byRule(*thick) : ""), at, layer, pen / 1e6, (pen < thin ? thin : fat) / 1e6);
            }
            if (silk && graphic.mirrored) add("text_mirrored", "the text " + placed.text + owner + " is written mirrored on its side of the board", at, layer, 0, 0);
            if (graphic.layer == DrawLayer::Edge) add("text_on_edge", "the text " + placed.text + owner + " is on the layer Edge.Cuts", at, layer, 0, 0);
            // "${DRC_ERROR fill this in}" in a text is a note to whoever checks the board; with a backslash before it it is only words.
            bool noted = false;
            for (const auto& [word, type] : {std::pair{"${DRC_ERROR", "note_error"}, std::pair{"${DRC_WARNING", "note_warning"}}) {
                for (std::size_t from = 0; (from = placed.text.find(word, from)) != std::string::npos; ++from) {
                    const std::size_t close = placed.text.find('}', from);
                    if (close == std::string::npos) break;
                    noted = true;
                    if (from > 0 && placed.text[from - 1] == '\\') continue;
                    const std::size_t begin = std::min(from + std::strlen(word) + 1, close);
                    add(type, "a text" + owner + " says: " + placed.text.substr(begin, close - begin), at, layer, 0, 0);
                }
            }
            if (const std::size_t open = noted ? std::string::npos : placed.text.find("${"); open != std::string::npos && placed.text.find('}', open) != std::string::npos) {
                add("unresolved_variable", "the text " + placed.text + owner + " has a variable nothing gives a value", at, layer, 0, 0);
            }
        }
        if (silk && edges && board.outline.size() >= 3) {
            std::vector<Shape> strokes;
            if (graphic.kind == FootprintGraphic::Kind::Text) {
                for (const auto& [from, to] : placedTextStrokes(placed)) strokes.push_back(Shape::capsule(toVec(from), toVec(to), static_cast<double>(textPenWidth(graphic)) / 2));
            } else if (graphic.kind == FootprintGraphic::Kind::Circle) {
                for (int k = 0; k < 32; ++k) {
                    const auto on = [&](int n) { const double a = 2 * 3.14159265358979323846 * n / 32; return Vec2{toVec(placed.points[0]).x + static_cast<double>(graphic.radius) * std::cos(a), toVec(placed.points[0]).y + static_cast<double>(graphic.radius) * std::sin(a)}; };
                    strokes.push_back(Shape::capsule(on(k), on(k + 1), static_cast<double>(graphic.width) / 2));
                }
            } else {
                for (std::size_t k = 0; k + 1 < placed.points.size(); ++k) strokes.push_back(Shape::capsule(toVec(placed.points[k]), toVec(placed.points[k + 1]), static_cast<double>(graphic.width) / 2));
            }
            bool found = false;
            std::vector<const std::vector<Point>*> rings = {&board.outline};
            for (const std::vector<Point>& cutout : board.cutouts) rings.push_back(&cutout);
            for (const Shape& stroke : strokes) {
                for (const std::vector<Point>* ring : rings) {
                    for (std::size_t e = 0; e < ring->size() && !found; ++e) {
                        found = distance(stroke, Shape::capsule(toVec((*ring)[e]), toVec((*ring)[(e + 1) % ring->size()]), 0)) <= 0;
                    }
                }
                if (found) {
                    add("silk_edge", (graphic.kind == FootprintGraphic::Kind::Text ? "the text " + placed.text : std::string("the silkscreen")) + owner + " runs over the edge of the board", middleOf(stroke), placed.back ? board.copperLayers - 1 : 0, 0, 0);
                    break;
                }
            }
        }
    }

    // ---- footprints: names, courtyards, and the board against its schematic ---------------------------------------------
    std::map<std::string, int> byReference;
    for (std::size_t f = 0; f < board.footprints.size(); ++f) {
        const Footprint& footprint = board.footprints[f];
        if (footprint.pads.empty()) continue;
        if (!footprint.reference.empty() && !byReference.emplace(footprint.reference, static_cast<int>(f)).second) {
            add("duplicate_footprint", "two footprints are called " + footprint.reference, footprint.position, -1, 0, 0);
        }
        if (asked("missing_courtyard") && std::none_of(footprint.graphics.begin(), footprint.graphics.end(), [](const FootprintGraphic& g) { return g.layer == DrawLayer::Courtyard; })) {
            add("missing_courtyard", footprint.reference + " has no courtyard", footprint.position, -1, 0, 0);
        }
    }
    if (!board.schematic.empty() && (asked("missing_footprint") || asked("extra_footprint") || asked("net_conflict"))) {
        const SchConnectivity nets = findSchematicNets(board.schematic);
        std::map<std::pair<std::string, std::string>, std::string> netOf;
        for (const SchNet& net : nets.nets) for (const auto& pin : net.pins) netOf[pin] = net.name;
        // A board from another program may call its nets otherwise than the schematic (GND and /GND, Net-(R1-Pad1) and
        // Net-(R1-1)). Two nets that go to the same pads are one whatever their names, unless the board has a net of
        // the name the schematic gives; and a net of one pad alone is as good as none.
        std::map<std::string, std::map<std::string, int>> onBoard, inDrawing;   // by the name on the one side, those on the other
        std::map<int, int> padsOn;
        const auto boardNet = [&](const Pad& pad) { return pad.net > 0 ? board.nets[static_cast<std::size_t>(pad.net)].name : std::string(); };
        for (const auto& [reference, index] : byReference) {
            std::set<std::string> told;
            for (const Pad& pad : board.footprints[static_cast<std::size_t>(index)].pads) {
                if (pad.name.empty() || pad.net <= 0 || !told.insert(pad.name).second) continue;
                ++padsOn[pad.net];
                const auto wanted = netOf.find({reference, pad.name});
                if (wanted != netOf.end()) ++onBoard[wanted->second][boardNet(pad)], ++inDrawing[boardNet(pad)][wanted->second];
            }
        }
        const auto mostOf = [](const std::map<std::string, int>& counts) {
            return std::max_element(counts.begin(), counts.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first;
        };
        const auto sameNet = [&](const Pad& pad, const std::string& is, const std::string& should) {
            if (is == should) return true;
            if (should.empty()) return padsOn[pad.net] < 2;
            if (is.empty() || board.findNet(should) >= 0) return false;
            return mostOf(onBoard.at(should)) == is && mostOf(inDrawing.at(is)) == should;
        };
        std::set<std::string> drawn;
        for (const SchSymbol& symbol : flattenSchematic(board.schematic).symbols) {
            if (symbol.symbol.power || symbol.reference.empty() || symbol.reference[0] == '#') continue;
            if (drawn.insert(symbol.reference).second && !byReference.count(symbol.reference) && !symbol.footprint.empty()) {
                add("missing_footprint", symbol.reference + " is in the schematic but not on the board", {}, -1, 0, 0);
            }
        }
        for (const auto& [reference, index] : byReference) {
            const Footprint& footprint = board.footprints[static_cast<std::size_t>(index)];
            if (!drawn.count(reference)) {
                add("extra_footprint", reference + " is on the board but not in the schematic", footprint.position, -1, 0, 0);
                continue;
            }
            std::set<std::string> told;
            for (const Pad& pad : footprint.pads) {
                if (pad.name.empty() || !told.insert(pad.name).second) continue;
                const auto wanted = netOf.find({reference, pad.name});
                const std::string is = boardNet(pad);
                const std::string should = wanted == netOf.end() ? std::string() : wanted->second;
                if (!sameNet(pad, is, should)) {
                    add("net_conflict", "pad " + reference + "." + pad.name + " is on " + (is.empty() ? "no net" : is) + ", in the schematic on " + (should.empty() ? "no net" : should), padPosition(footprint, pad), -1, 0, 0);
                }
            }
        }
    }
    if (asked("copper_sliver")) {
        const std::vector<CopperItem> plain = collectCopper(board, false);
        for (int layer = 0; layer < board.copperLayers; ++layer) {
            for (const Sliver& one : copperSlivers(board, plain, layer)) {
                char angle[32];
                std::snprintf(angle, sizeof angle, "%.0f", one.degrees);
                add("copper_sliver", "the copper on " + board.layerName(layer) + " runs out into a point of " + angle + " degrees", one.at, layer, one.degrees, 20);
            }
        }
    }
    if (asked("footprint_type")) {
        for (const Footprint& footprint : board.footprints) {
            if (footprint.mounting == Mounting::Unsaid) continue;
            // The holes that carry heat away, the pegs and the marks of a part say nothing of how it is soldered.
            const auto any = [&](PadType type) {
                return std::any_of(footprint.pads.begin(), footprint.pads.end(), [&](const Pad& pad) { return pad.type == type && (pad.use == PadUse::Usual || pad.use == PadUse::Bga || pad.use == PadUse::TestPoint || pad.use == PadUse::PressFit); });
            };
            const bool holes = any(PadType::ThroughHole), surface = any(PadType::Smd);
            if (!holes && !surface) continue;
            if (holes == (footprint.mounting == Mounting::ThroughHole)) continue;
            add("footprint_type", footprint.reference + (holes ? " says it is soldered on the surface but has pads with holes" : " says it is soldered through holes but has pads on the surface alone"), footprint.position, -1, 0, 0);
        }
    }
}

}  // namespace ctrleda::drc
