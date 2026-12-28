#include "MoreChecks.h"

#include "ctrleda/core/Length.h"
#include "ctrleda/core/Zones.h"
#include "ctrleda/drc/Drc.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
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
    RuleItem asked;
    switch (item.kind) {
        case CopperItem::Kind::Pad: asked.kind = RuleItem::Kind::Pad; asked.padIndex = item.padIndex; break;
        case CopperItem::Kind::Track: asked.kind = RuleItem::Kind::Track; break;
        case CopperItem::Kind::Via: asked.kind = RuleItem::Kind::Via; break;
        case CopperItem::Kind::Zone: asked.kind = RuleItem::Kind::Zone; break;
    }
    asked.index = item.index;
    asked.net = item.net;
    asked.layer = item.layer;
    asked.shape = item.shape;
    return asked;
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
        pairs(custom.widest("physical_clearance"), [&](const CopperItem& a, const CopperItem& b) {
            // Strokes of one pour, and pads of one footprint, are one thing.
            return !(a.kind == b.kind && a.index == b.index && (a.kind == CopperItem::Kind::Zone || a.kind == CopperItem::Kind::Pad));
        }, [&](const CopperItem& a, const CopperItem& b) {
            const RuleItem ra = ruleItem(board, a), rb = ruleItem(board, b);
            const RuleConstraint* rule = custom.find(board, "physical_clearance", ra, &rb, a.layer >= 0 ? a.layer : b.layer);
            if (!rule || !rule->min) return;
            const double gap = distance(a.shape, b.shape);
            if (gap + kSlack >= *rule->min) return;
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
            if (via.net == 0) continue;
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
            if (custom.find(board, "via_dangling", item)) continue;
            add("dangling_via", "via " + std::to_string(v) + " of " + board.nets[static_cast<std::size_t>(via.net)].name + (layers.empty() ? " joins nothing" : " joins copper on one layer only"), via.position, -1, 0, 0);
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
            if (const std::size_t open = placed.text.find("${"); open != std::string::npos && placed.text.find('}', open) != std::string::npos) {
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
                const std::string is = pad.net > 0 ? board.nets[static_cast<std::size_t>(pad.net)].name : std::string();
                const std::string should = wanted == netOf.end() ? std::string() : wanted->second;
                if (is != should) {
                    add("net_conflict", "pad " + reference + "." + pad.name + " is on " + (is.empty() ? "no net" : is) + ", in the schematic on " + (should.empty() ? "no net" : should), padPosition(footprint, pad), -1, 0, 0);
                }
            }
        }
    }
}

}  // namespace ctrleda::drc
